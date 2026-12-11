#!/usr/bin/env python3
"""
bench_tcp_vs_udp.py —— Level 10 量化对比: TCP / 裸 UDP / 可靠 UDP (rudp)

三组传输都打到同一台 ctrl_server (同端口, TCP+UDP 双栈), 保证公平:
  tcp      : 原始 TCP 长连接, 行协议 (STATUS\\n → 读一行)
  udp_raw  : 原始 UDP 数据报, 无可靠性 (发 b"STATUS" → 等一个数据报)
  udp_rudp : Python 实现的 rudp 客户端 (序号/ACK/超时重传/CRC16, 与 C 端线格式一致)

两个阶段:
  阶段1 (无丢包): 并发 1/10/50/100/200 → 延迟 avg/p50/p95/p99, 吞吐, CPU%
  阶段2 (丢包注入): 固定并发 20, 注入 loss 0/5/10/20% → 实测丢包率 + 延迟
     预期: tcp / udp_rudp 实测丢包≈0; udp_raw 实测丢包≈注入值.

tc netem 作用在 lo, 会影响所有回环流量 → 仅在阶段2 临每组 add, 测完立即 del,
阶段1 全程保证 lo 干净. 脚本结束时再次 tc_clear 防御性恢复.

输出: ../data/l10_tcp_vs_udp.csv
"""
import subprocess, time, socket, struct, threading, os, signal, statistics, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = os.path.join(HERE, "ctrl_server")
DATA, TX = "../data/ber_rx_l8.dat", "../data/ber_tx_l8.dat"
HOST = "127.0.0.1"
OUT = os.path.join(HERE, "..", "data", "l10_tcp_vs_udp.csv")
PORT_BASE = 16200

# ---------------- crc16 (与 C 端 rudp.c 一致: poly 0x1021, init 0xFFFF) ----------------
def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc

# ---------------- rudp 客户端 (线格式: [seq:4 BE][type:1][dlen:2 BE][payload][crc:2 BE]) ----------------
class RudpClient:
    """可靠 UDP 客户端 (线格式与 C 端 rudp.c 一致).
    每次调用新建 UDP socket 且序号恒为 1, 复刻 C 端 ctrl_client 的短连接行为:
    长连接 + 递增序号会与服务端 (来源,序号) 去重状态发生并发竞态, 导致部分客户端
    被饿死收不到 ACK (实测 c>=3 即出现 ack_timeout); 短连接每次新端口则无此问题."""
    def __init__(self, port):
        self.peer = (HOST, port)

    def call(self, cmd, recv_timeout=3.0, retx_timeout=0.2, max_retx=10):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        seq = 1
        data = cmd.encode()
        pkt = struct.pack(">IBH", seq, 0, len(data)) + data
        pkt += struct.pack(">H", crc16(pkt))
        s.settimeout(retx_timeout)
        ok = False
        try:
            for _ in range(max_retx + 1):
                s.sendto(pkt, self.peer)
                try:
                    abuf, _ = s.recvfrom(64)
                except socket.timeout:
                    continue
                if len(abuf) >= 7 and abuf[4] == 1:  # ACK
                    rcrc = struct.unpack(">H", abuf[5:7])[0]
                    if crc16(abuf[:5]) == rcrc and struct.unpack(">I", abuf[:4])[0] == seq:
                        ok = True
                        break
            if not ok:
                return None
            s.settimeout(recv_timeout)
            while True:
                try:
                    rpkt, frm = s.recvfrom(2048)
                except socket.timeout:
                    return None
                if len(rpkt) < 9 or rpkt[4] != 0:   # 不是 DATA
                    continue
                dlen = struct.unpack(">H", rpkt[5:7])[0]
                if dlen > 1400 or len(rpkt) < 7 + dlen + 2:
                    continue
                if crc16(rpkt[:7 + dlen]) != struct.unpack(">H", rpkt[7 + dlen:9 + dlen])[0]:
                    continue
                ack = rpkt[:4] + bytes([1])
                ack += struct.pack(">H", crc16(ack))
                s.sendto(ack, frm)
                return rpkt[7:7 + dlen].decode(errors="replace")
        finally:
            s.close()

    def close(self):
        pass

# ---------------- 服务器生命周期 ----------------
def start_server(port, workers):
    subprocess.run(["pkill", "-f", "ctrl_server --port"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.3)
    lf = open("/tmp/bench_srv_%d.log" % port, "w")
    p = subprocess.Popen(
        [SERVER, "--port", str(port), "--workers", str(workers),
         "--data", DATA, "--tx", TX],
        stdout=lf, stderr=subprocess.STDOUT, start_new_session=True, cwd=HERE)
    # 探活 (TCP 原始 socket, 响应含 ber= 即就绪且是我们的服务)
    for _ in range(80):
        try:
            s = socket.create_connection((HOST, port), timeout=0.5)
            s.sendall(b"STATUS\n"); s.settimeout(0.5); d = b""
            while b"\n" not in d:
                c = s.recv(4096)
                if not c: break
                d += c
            s.close()
            if b"ber=" in d:
                # 启动数据流 (让服务器处于真实负载)
                tcp_raw(port, "START")
                time.sleep(0.8)
                return p
        except OSError:
            time.sleep(0.1)
    try: p.kill()
    except Exception: pass
    raise RuntimeError("server not up on port %d" % port)

def tcp_raw(port, line, timeout=2.0):
    try:
        s = socket.create_connection((HOST, port), timeout=timeout)
        s.sendall((line + "\n").encode()); s.settimeout(timeout); d = b""
        while b"\n" not in d:
            c = s.recv(4096)
            if not c: break
            d += c
        s.close()
        return d.decode(errors="replace").strip()
    except OSError:
        return ""

def shutdown_server(p, port, timeout=20.0):
    tcp_raw(port, "SHUTDOWN")
    t0 = time.time()
    while time.time() - t0 < timeout:
        if p.poll() is not None:
            return True
        r = subprocess.run(["pgrep", "-f", "ctrl_server --port %d" % port], capture_output=True)
        if r.returncode != 0:
            return True
        time.sleep(0.3)
    try: os.killpg(os.getpgid(p.pid), signal.SIGKILL)
    except Exception: pass
    return False

# ---------------- tc netem 丢包注入 (sudo -n 免密, 仅 /usr/sbin/tc) ----------------
def tc_clear():
    subprocess.run(["sudo", "-n", "tc", "qdisc", "del", "dev", "lo", "root"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def tc_set(loss_pct):
    tc_clear()
    if loss_pct <= 0:
        return
    r = subprocess.run(["sudo", "-n", "tc", "qdisc", "add", "dev", "lo", "root",
                        "netem", "loss", "%d%%" % loss_pct],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        raise RuntimeError("tc add failed: " + r.stdout.strip())

def tc_verify():
    """返回 lo 当前 qdisc 描述 (用于日志/确认)."""
    r = subprocess.run(["sudo", "-n", "tc", "qdisc", "show", "dev", "lo"],
                       capture_output=True, text=True)
    return (r.stdout or "").strip()

# ---------------- CPU 采样 (/proc/pid/stat, 同 L9) ----------------
def proc_cpu(pid, dur):
    def read():
        with open("/proc/%d/stat" % pid) as f:
            fs = f.read().split()
        return int(fs[13]) + int(fs[14])
    a = read(); time.sleep(dur); b = read()
    clk = os.sysconf(os.sysconf_names["SC_CLK_TCK"])
    return (b - a) / clk / dur * 100.0

# ---------------- 各传输的 worker 线程 ----------------
def worker_tcp(port, stop, latencies, errs, lock):
    s = None
    while not stop[0]:
        if s is None:
            try:
                s = socket.create_connection((HOST, port), timeout=4.0)
                s.settimeout(4.0)
            except Exception:
                with lock: errs[0] += 1
                time.sleep(0.05); continue
        try:
            t0 = time.perf_counter()
            s.sendall(b"STATUS\n")
            d = b""
            while b"\n" not in d:
                c = s.recv(4096)
                if not c: raise EOFError
                d += c
            t1 = time.perf_counter()
            with lock: latencies.append((t1 - t0) * 1000.0)
        except Exception:
            with lock: errs[0] += 1
            try: s.close()
            except: pass
            s = None
    if s is not None:
        try: s.close()
        except: pass

def worker_raw(port, stop, latencies, errs, lock):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(2.0)
    while not stop[0]:
        try:
            t0 = time.perf_counter()
            s.sendto(b"STATUS", (HOST, port))
            data, _ = s.recvfrom(2048)
            t1 = time.perf_counter()
            with lock: latencies.append((t1 - t0) * 1000.0)
        except socket.timeout:
            with lock: errs[0] += 1
        except Exception:
            with lock: errs[0] += 1
            try: s.close()
            except: pass
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.settimeout(2.0)
    s.close()

def worker_rudp(port, stop, latencies, errs, lock):
    rc = RudpClient(port)
    while not stop[0]:
        t0 = time.perf_counter()
        r = rc.call("STATUS", recv_timeout=3.0)
        t1 = time.perf_counter()
        if r is not None:
            with lock: latencies.append((t1 - t0) * 1000.0)
        else:
            with lock: errs[0] += 1
    rc.close()

WORKERS = {"tcp": worker_tcp, "udp_raw": worker_raw, "udp_rudp": worker_rudp}

def bench_one(transport, concurrency, port, srv_pid, dur):
    latencies = []; errs = [0]; stop = [False]; lock = threading.Lock()
    threads = [threading.Thread(target=WORKERS[transport],
                                args=(port, stop, latencies, errs, lock))
               for _ in range(concurrency)]
    cpu_val = [-1.0]
    ct = threading.Thread(target=lambda: cpu_val.__setitem__(0, _safe_cpu(srv_pid, dur)))
    ct.start()
    t_start = time.perf_counter()
    for t in threads: t.start()
    time.sleep(dur)
    stop[0] = True
    for t in threads: t.join()
    ct.join()
    elapsed = time.perf_counter() - t_start
    nreq = len(latencies)
    avg = statistics.mean(latencies) if latencies else 0.0
    def pct(p):
        if not latencies: return 0.0
        s2 = sorted(latencies); k = int(len(s2) * p / 100)
        return s2[min(k, len(s2) - 1)]
    total = nreq + errs[0]
    loss = (errs[0] / total * 100.0) if total > 0 else 0.0
    rps = nreq / elapsed if elapsed > 0 else 0.0
    return dict(nreq=nreq, avg=avg, p50=pct(50), p95=pct(95), p99=pct(99),
                rps=rps, loss=loss, cpu=cpu_val[0], errs=errs[0])

def _safe_cpu(pid, dur):
    try:
        return proc_cpu(pid, dur)
    except Exception:
        return -1.0

def main():
    tc_clear()  # 防御: 确保起步 lo 干净
    print("lo start:", tc_verify(), flush=True)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    rows = []
    port = PORT_BASE
    try:
        for transport in ["tcp", "udp_raw", "udp_rudp"]:
            port += 1
            print("\n===== transport=%s port=%d =====" % (transport, port), flush=True)
            p = start_server(port, 4)
            try:
                # 阶段1: 无丢包, 并发扩展
                for c in [1, 10, 50, 100, 200]:
                    print("  [scale] c=%-3d ..." % c, end=" ", flush=True)
                    m = bench_one(transport, c, port, p.pid, 5.0)
                    print("nreq=%d avg=%.2fms p99=%.2f rps=%.0f loss=%.1f%% cpu=%.1f%%"
                          % (m["nreq"], m["avg"], m["p99"], m["rps"], m["loss"], m["cpu"]), flush=True)
                    rows.append((transport, 0, c, 5.0, m))
                    time.sleep(1.0)
                # 阶段2: 丢包注入, 固定并发 20
                for loss in [0, 5, 10, 20]:
                    tc_set(loss); time.sleep(0.4)
                    print("  [loss ] inj=%-2d%% lo=%s ..." % (loss, tc_verify()), end=" ", flush=True)
                    m = bench_one(transport, 20, port, p.pid, 6.0)
                    print("nreq=%d avg=%.2fms p99=%.2f rps=%.0f measured_loss=%.1f%% cpu=%.1f%%"
                          % (m["nreq"], m["avg"], m["p99"], m["rps"], m["loss"], m["cpu"]), flush=True)
                    rows.append((transport, loss, 20, 6.0, m))
                    tc_clear(); time.sleep(0.4)
            finally:
                ok = shutdown_server(p, port)
                print("  server shutdown:", "clean" if ok else "KILLED", flush=True)
                time.sleep(1.2)
    finally:
        tc_clear()  # 最终防御性恢复
    print("\nlo final:", tc_verify(), flush=True)

    with open(OUT, "w") as f:
        f.write("transport,loss_inj_pct,concurrency,dur_s,nreq,avg_ms,p50_ms,p95_ms,p99_ms,"
                "req_per_s,measured_loss_pct,cpu_pct\n")
        for transport, loss, c, dur, m in rows:
            f.write("%s,%d,%d,%.1f,%d,%.3f,%.3f,%.3f,%.3f,%.1f,%.2f,%.1f\n"
                    % (transport, loss, c, dur, m["nreq"], m["avg"], m["p50"], m["p95"],
                       m["p99"], m["rps"], m["loss"], m["cpu"]))
    print("\nwrote", OUT, flush=True)

if __name__ == "__main__":
    main()

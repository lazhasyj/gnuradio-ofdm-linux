#!/usr/bin/env python3
"""
bench_select_poll.py —— Level 9 压测: select vs poll
并发客户端数 1/10/50/100/200, 每个长连接循环发 STATUS, 测延迟 + 服务器 CPU%
输出: ../data/l9_select_vs_poll.csv

注意: 端口基址选在 15100 段, 避开本机 Docker Elasticsearch 占用的
9010/9011/9210/9310 (曾导致 poll 200 绑定失败 + 连到 ES 的假象).
"""
import subprocess, time, socket, threading, os, sys, statistics, signal, re

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = os.path.join(HERE, "ctrl_server")
DATA = "../data/ber_rx_l8.dat"
TX = "../data/ber_tx_l8.dat"
OUT = "../data/l9_select_vs_poll.csv"


def start_server(io, workers, port):
    subprocess.run(["pkill", "-f", "ctrl_server --io"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.3)
    p = subprocess.Popen(
        [SERVER, "--io", io, "--workers", str(workers),
         "--port", str(port), "--data", DATA, "--tx", TX],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, cwd=HERE)
    for _ in range(80):
        try:
            s = socket.create_connection(("127.0.0.1", port), timeout=0.5)
            # 身份校验: 确认是我们的 ctrl_server (响应含 ber=), 而非端口上的其他服务
            s.sendall(b"STATUS\n")
            s.settimeout(0.5)
            d = b""
            while b"\n" not in d:
                c = s.recv(4096)
                if not c:
                    break
                d += c
            s.close()
            if b"ber=" in d:
                return p
            # 连得上但不是我们的服务器 (端口被占) → 等一下重试, 最终会报错
            time.sleep(0.1)
        except OSError:
            time.sleep(0.1)
    # 失败时打印服务器日志帮助定位
    try:
        p.kill()
    except Exception:
        pass
    raise RuntimeError("server not up (or port %d occupied by another service)" % port)


def send_cmd(port, cmd, timeout=2.0):
    s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
    s.sendall((cmd + "\n").encode())
    data = b""
    s.settimeout(timeout)
    while b"\n" not in data:
        chunk = s.recv(4096)
        if not chunk:
            break
        data += chunk
    s.close()
    return data.decode(errors="replace")


def proc_cpu(pid, dur):
    def read():
        with open("/proc/%d/stat" % pid) as f:
            fs = f.read().split()
        return int(fs[13]) + int(fs[14])  # utime + stime
    a = read()
    time.sleep(dur)
    b = read()
    clk = os.sysconf(os.sysconf_names["SC_CLK_TCK"])
    return (b - a) / clk / dur * 100.0


def bench_one(io, concurrency, port, dur=5.0):
    p = start_server(io, 4, port)
    try:
        send_cmd(port, "START")
        time.sleep(0.8)  # 让数据流跑起来
        latencies = []
        errs = [0]
        cerr = [0]  # connect 失败
        rerr = [0]  # recv 超时/异常
        stop = [False]
        lock = threading.Lock()

        def worker():
            s = None
            while not stop[0]:
                if s is None:
                    try:
                        s = socket.create_connection(("127.0.0.1", port), timeout=4.0)
                        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                        s.settimeout(4.0)
                    except Exception:
                        errs[0] += 1
                        cerr[0] += 1
                        time.sleep(0.1)
                        continue
                try:
                    t0 = time.perf_counter()
                    s.sendall(b"STATUS\n")
                    data = b""
                    while b"\n" not in data:
                        chunk = s.recv(4096)
                        if not chunk:
                            raise EOFError
                        data += chunk
                    t1 = time.perf_counter()
                    with lock:
                        latencies.append((t1 - t0) * 1000.0)
                except Exception:
                    errs[0] += 1
                    rerr[0] += 1
                    try:
                        s.close()
                    except Exception:
                        pass
                    s = None
            if s is not None:
                try:
                    s.close()
                except Exception:
                    pass

        cpu_val = [-1.0]

        threads = [threading.Thread(target=worker) for _ in range(concurrency)]
        for t in threads:
            t.start()
        # 恢复 CPU 采样: poll 200 崩溃已查明是端口 9210 撞上 Docker ES, 与采样无关
        def cpu_sampler():
            try:
                cpu_val[0] = proc_cpu(p.pid, dur)
            except Exception:
                cpu_val[0] = -1.0
        ct = threading.Thread(target=cpu_sampler)
        ct.start()
        time.sleep(dur)
        stop[0] = True
        for t in threads:
            t.join()
        ct.join()

        nreq = len(latencies)
        avg = statistics.mean(latencies) if latencies else 0.0

        def pct(p):
            if not latencies:
                return 0.0
            s2 = sorted(latencies)
            k = int(len(s2) * p / 100)
            return s2[min(k, len(s2) - 1)]

        alive = os.path.exists("/proc/%d" % p.pid)
        print("    [diag] cerr=%d rerr=%d server_alive=%s" % (cerr[0], rerr[0], alive), flush=True)
        return nreq, avg, pct(50), pct(95), pct(99), errs[0], cpu_val[0]
    finally:
        try:
            send_cmd(port, "SHUTDOWN", timeout=2.0)
        except Exception:
            pass
        try:
            os.killpg(os.getpgid(p.pid), signal.SIGTERM)
        except Exception:
            pass
        try:
            p.wait(timeout=3)
        except Exception:
            try:
                p.kill()
            except Exception:
                pass


def main():
    rows = []
    port = 15100  # 避开 Docker ES 占用的 9010/9011/9210/9310
    for io in ["select", "poll"]:
        for c in [1, 10, 50, 100, 200]:
            port += 1
            print("io=%s concurrency=%3d ..." % (io, c), flush=True)
            nreq, avg, p50, p95, p99, errs, cpu = bench_one(io, c, port)
            print("   nreq=%d avg=%.3fms p50=%.3f p95=%.3f p99=%.3f errs=%d cpu=%.1f%%"
                  % (nreq, avg, p50, p95, p99, errs, cpu), flush=True)
            rows.append((io, c, nreq, avg, p50, p95, p99, errs, cpu))
            time.sleep(2.5)  # 等 TIME_WAIT 回收, 避免端口耗尽连锁
    os.makedirs(os.path.join(HERE, "..", "data"), exist_ok=True)
    out_path = os.path.join(HERE, "..", "data", "l9_select_vs_poll.csv")
    with open(out_path, "w") as f:
        f.write("io,concurrency,nreq,avg_ms,p50_ms,p95_ms,p99_ms,errs,cpu_pct\n")
        for r in rows:
            f.write(",".join(str(x) for x in r) + "\n")
    print("wrote", out_path)


if __name__ == "__main__":
    main()

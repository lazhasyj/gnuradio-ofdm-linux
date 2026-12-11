#!/usr/bin/env python3
"""
verify_l10.py —— Level 10 正确性验证
矩阵: 协议 {tcp, udp} × workers {1, 4, 8} = 6 配置
断言:
  1. ber == 基线 6.164e-05 (START 前后都应相等, 证明计算正确且协议不破坏数据)
  2. workers 字段 == 请求值 (初始 / 运行中 / SET_WORKERS 切换后)
  3. START 后 blocks 增长 (数据源线程真的在跑)
  4. 命令响应正常返回 (协议路径打通)
  5. 跨协议一致性: UDP 改的 workers, TCP 能读到同一值 (共享状态)

用法: 在 l10_socket/ 目录下  python3 verify_l10.py
退出码: 0=全过, 1=有失败
"""
import subprocess, time, socket, os, signal, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = os.path.join(HERE, "ctrl_server")
CLIENT = os.path.join(HERE, "ctrl_client")
DATA, TX = "../data/ber_rx_l8.dat", "../data/ber_tx_l8.dat"
HOST = "127.0.0.1"
BASE = 6.164e-05
PORT_BASE = 16120          # 避开 Docker ES 的 9xxx 段


def parse(st, key):
    m = re.search(r"%s=(\S+)" % key, st)
    return m.group(1) if m else None


def wait_ready(port, timeout=8.0):
    """TCP 原始 socket 探活: 响应含 ber= 即就绪 (同时做身份校验, 防连到别的服务)."""
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            s = socket.create_connection((HOST, port), timeout=0.5)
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
                return True
        except OSError:
            time.sleep(0.1)
    return False


def client_call(proto, port, *args, timeout=8.0):
    """调用 ctrl_client 二进制; 返回 (输出字符串, 是否成功)."""
    cmd = [CLIENT]
    if proto != "tcp":
        cmd += ["--proto", proto]
    cmd += [HOST, str(port)] + [str(a) for a in args]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        out = (r.stdout or "").strip()
        if r.returncode != 0:
            return "ERR rc=%d %s" % (r.returncode, (r.stderr or out).strip()[:200]), False
        return out, True
    except subprocess.TimeoutExpired:
        return "TIMEOUT", False


def tcp_raw(port, line, timeout=2.0):
    """TCP 原始 socket 发一行命令, 返回响应 (用于探活 / SHUTDOWN / 跨协议读)."""
    try:
        s = socket.create_connection((HOST, port), timeout=timeout)
        s.sendall((line + "\n").encode())
        s.settimeout(timeout)
        d = b""
        while b"\n" not in d:
            c = s.recv(4096)
            if not c:
                break
            d += c
        s.close()
        return d.decode(errors="replace").strip()
    except OSError as e:
        return "ERR %s" % e


def shutdown_and_wait(p, port, timeout=15.0):
    """发 SHUTDOWN (TCP), 轮询进程退出; 满载时 tp_shutdown 排空队列需 ~3s."""
    tcp_raw(port, "SHUTDOWN")
    t0 = time.time()
    while time.time() - t0 < timeout:
        if p.poll() is not None:
            return True
        r = subprocess.run(["pgrep", "-f", "ctrl_server --port %d" % port],
                           capture_output=True)
        if r.returncode != 0:
            return True
        time.sleep(0.2)
    return False


def main():
    ok_all = True
    port = PORT_BASE
    for proto in ["tcp", "udp"]:
        for w in [1, 4, 8]:
            port += 1
            log = "/tmp/v_l10_%s_%d.log" % (proto, w)
            lf = open(log, "w")
            p = subprocess.Popen(
                [SERVER, "--port", str(port), "--workers", str(w),
                 "--data", DATA, "--tx", TX],
                stdout=lf, stderr=subprocess.STDOUT,
                start_new_session=True, cwd=HERE)
            try:
                if not wait_ready(port):
                    print("[FAIL] proto=%-3s workers=%d  服务器未就绪" % (proto, w))
                    ok_all = False
                    continue

                # 1) 初始 STATUS (未 START)
                st1, ok1 = client_call(proto, port, "STATUS")
                ber1 = float(parse(st1, "ber")) if parse(st1, "ber") else None
                wk1 = parse(st1, "workers")
                blk1 = int(parse(st1, "blocks")) if parse(st1, "blocks") else None

                # 2) START → 等数据跑起来 → 再 STATUS
                client_call(proto, port, "START")
                time.sleep(1.2)
                st2, ok2 = client_call(proto, port, "STATUS")
                ber2 = float(parse(st2, "ber")) if parse(st2, "ber") else None
                wk2 = parse(st2, "workers")
                blk2 = int(parse(st2, "blocks")) if parse(st2, "blocks") else None

                # 3) SET_WORKERS 切换到另一个值 → 本协议读回 → TCP 跨协议读回
                other = 4 if w != 4 else 2
                client_call(proto, port, "SET_WORKERS", other)
                time.sleep(0.4)
                st3, ok3 = client_call(proto, port, "STATUS")
                wk3 = parse(st3, "workers")
                cross = tcp_raw(port, "STATUS")   # 跨协议: 总是用 TCP 读
                wk_cross = parse(cross, "workers")

                checks = [
                    ("ber(初始)==基线", ber1 is not None and abs(ber1 - BASE) < 1e-9),
                    ("ber(运行后)==基线", ber2 is not None and abs(ber2 - BASE) < 1e-9),
                    ("workers 初始==%d" % w, wk1 == str(w)),
                    ("workers 运行==%d" % w, wk2 == str(w)),
                    ("SET_WORKERS 生效(本协议)==%d" % other, wk3 == str(other)),
                    ("跨协议一致 workers==%d" % other, wk_cross == str(other)),
                    ("START 后 blocks 增长", blk2 is not None and blk1 is not None and blk2 > blk1),
                    ("命令响应正常", ok1 and ok2 and ok3),
                ]
                passed = all(c[1] for c in checks)
                if not passed:
                    ok_all = False
                tag = "PASS" if passed else "FAIL"
                print("[%s] proto=%-3s w=%d | ber1=%.3e ber2=%.3e | blk %s→%s | "
                      "wk1=%s wk2=%s wk3=%s cross=%s"
                      % (tag, proto, w, ber1 or -1, ber2 or -1, blk1, blk2,
                         wk1, wk2, wk3, wk_cross))
                for name, c in checks:
                    if not c:
                        print("       x %s" % name)
            finally:
                clean = shutdown_and_wait(p, port)
                if not clean:
                    try:
                        os.killpg(os.getpgid(p.pid), signal.SIGKILL)
                    except Exception:
                        pass
                    print("       (强制杀掉残留进程 %d)" % p.pid)
                    ok_all = False
                lf.close()
            time.sleep(0.8)   # 等 TIME_WAIT 回收, 避免端口耗尽

    print()
    if ok_all:
        print("==== ALL PASS ====")
        sys.exit(0)
    else:
        print("==== SOME FAILED ====")
        sys.exit(1)


if __name__ == "__main__":
    main()

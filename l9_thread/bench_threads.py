#!/usr/bin/env python3
"""
bench_threads.py —— Level 9 压测: 多线程加速
workers = 1/2/4/8, 每配置跑 3 次取中位数, 测 BER 吞吐率 (块/秒) 与加速比
输出: ../data/l9_thread_scale.csv
"""
import subprocess, time, socket, os, statistics, re, signal

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = os.path.join(HERE, "ctrl_server")
DATA = "../data/ber_rx_l8.dat"
TX = "../data/ber_tx_l8.dat"


def start_server(workers, port):
    subprocess.run(["pkill", "-f", "ctrl_server --io"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.3)
    p = subprocess.Popen(
        [SERVER, "--io", "select", "--workers", str(workers),
         "--port", str(port), "--data", DATA, "--tx", TX],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, cwd=HERE)
    for _ in range(50):
        try:
            s = socket.create_connection(("127.0.0.1", port), timeout=0.5)
            s.close()
            return p
        except OSError:
            time.sleep(0.1)
    raise RuntimeError("server not up on port %d" % port)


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


def get_blocks(port):
    resp = send_cmd(port, "STATUS")
    m = re.search(r"blocks=(\d+)", resp)
    return int(m.group(1)) if m else 0


def bench_workers(workers, port, dur=5.0, runs=3):
    tputs = []
    for r in range(runs):
        p = start_server(workers, port)
        try:
            send_cmd(port, "START")
            time.sleep(1.0)  # 预热, 让队列填充
            b0 = get_blocks(port)
            t0 = time.perf_counter()
            time.sleep(dur)
            b1 = get_blocks(port)
            t1 = time.perf_counter()
            tput = (b1 - b0) / (t1 - t0)
            tputs.append(tput)
            print("  workers=%d run%d: blocks %d->%d  tput=%.2f blk/s"
                  % (workers, r + 1, b0, b1, tput), flush=True)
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
        time.sleep(1.0)
    return statistics.median(tputs)


def main():
    port = 9300
    rows = []
    base = None
    for w in [1, 2, 4, 8]:
        port += 1
        print("workers=%d" % w, flush=True)
        tp = bench_workers(w, port)
        if base is None:
            base = tp
        sp = tp / base if base else 0.0
        rows.append((w, tp, sp))
        print("  => median tput=%.2f blk/s  speedup=%.2fx" % (tp, sp), flush=True)
    out_path = os.path.join(HERE, "..", "data", "l9_thread_scale.csv")
    os.makedirs(os.path.join(HERE, "..", "data"), exist_ok=True)
    with open(out_path, "w") as f:
        f.write("workers,tput_blks_per_s,speedup\n")
        for w, tp, sp in rows:
            f.write("%d,%.3f,%.3f\n" % (w, tp, sp))
    print("wrote", out_path)


if __name__ == "__main__":
    main()

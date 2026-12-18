#!/usr/bin/env python3
"""
bench_io.py —— Level 14 压测: select vs poll vs epoll
并发客户端数 1/10/50/100/200/500, 每个长连接循环发 STATUS,
测延迟 (avg/P50/P95/P99) + 吞吐 (req/s) + 服务器 CPU%.
输出: ../data/l14_io_compare.csv

端口基址选 15100 段, 避开本机 Docker Elasticsearch 占用的
9010/9011/9210/9310 (曾导致 poll 高并发绑定失败 + 连到 ES 的假象).
"""
import subprocess, time, socket, threading, os, sys, statistics, signal

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = os.path.abspath(os.path.join(HERE, "..", "build", "bin", "l14_server"))
DATA = os.path.abspath(os.path.join(HERE, "..", "data", "ber_rx_l8.dat"))
TX = os.path.abspath(os.path.join(HERE, "..", "data", "ber_tx_l8.dat"))
OUT = os.path.abspath(os.path.join(HERE, "..", "data", "l14_io_compare.csv"))


def start_server(io, workers, port):
    subprocess.run(["pkill", "-f", "l14_server"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.3)
    p = subprocess.Popen(
        [SERVER, "--io", io, "--workers", str(workers),
         "--port", str(port), "--data", DATA, "--tx", TX, "--log-level", "2"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, cwd=HERE)
    for _ in range(80):
        try:
            s = socket.create_connection(("127.0.0.1", port), timeout=0.5)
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
            time.sleep(0.1)
        except OSError:
            time.sleep(0.1)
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
        return int(fs[13]) + int(fs[14])
    a = read()
    time.sleep(dur)
    b = read()
    clk = os.sysconf(os.sysconf_names["SC_CLK_TCK"])
    return (b - a) / clk / dur * 100.0


def bench_one(io, concurrency, port, dur=5.0):
    p = start_server(io, 4, port)
    try:
        send_cmd(port, "START")
        time.sleep(0.8)
        latencies = []
        errs = [0]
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
        print("    [diag] errs=%d server_alive=%s" % (errs[0], alive), flush=True)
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
    port = 15100
    for io in ["select", "poll", "epoll"]:
        for c in [1, 10, 50, 100, 200, 500]:
            port += 1
            print("io=%-6s concurrency=%3d ..." % (io, c), flush=True)
            nreq, avg, p50, p95, p99, errs, cpu = bench_one(io, c, port)
            tput = nreq / 5.0
            print("   nreq=%d tput=%.1f req/s avg=%.3fms p50=%.3f p95=%.3f p99=%.3f errs=%d cpu=%.1f%%"
                  % (nreq, tput, avg, p50, p95, p99, errs, cpu), flush=True)
            rows.append((io, c, nreq, tput, avg, p50, p95, p99, errs, cpu))
            time.sleep(2.5)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "w") as f:
        f.write("io,concurrency,nreq,tput_rps,avg_ms,p50_ms,p95_ms,p99_ms,errs,cpu_pct\n")
        for r in rows:
            f.write(",".join(str(x) for x in r) + "\n")
    print("wrote", OUT)


if __name__ == "__main__":
    main()

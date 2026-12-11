#!/usr/bin/env python3
"""run_compare.py — Level 8: 跑 5 种 IPC 各 N 次, 解析吞吐率/延迟, 输出中位数统计表.
在 l8_ipc/ 目录下运行: python3 run_compare.py [N]
"""
import subprocess, re, statistics, sys, os, csv

BIN = "./ipc_bench"
FILE = "../data/signal.dat"
CHUNK = "65536"
IPCS = ["pipe", "fifo", "shm", "msgq", "sem"]
N = int(sys.argv[1]) if len(sys.argv) > 1 else 10

re_tput = re.compile(r"throughput=([\d.]+) MiB/s")
re_lat  = re.compile(r"lat\(us\) min=(\d+) avg=(\d+) max=(\d+)")
re_cor  = re.compile(r"corrupt=(\d+)")

def run_one(ipc):
    p = subprocess.run([BIN, "--ipc", ipc, "--file", FILE, "--chunk", CHUNK],
                       capture_output=True, text=True, timeout=60)
    out = p.stdout + p.stderr
    t = re_tput.search(out); l = re_lat.search(out); c = re_cor.search(out)
    if not (t and l and c):
        return None
    return {
        "tput": float(t.group(1)),
        "lat_min": int(l.group(1)),
        "lat_avg": int(l.group(2)),
        "lat_max": int(l.group(3)),
        "corrupt": int(c.group(1)),
    }

rows = []
print(f"{'ipc':6} {'reps':>4} {'tput_med':>9} {'tput_mean':>9} {'tput_min':>8} {'tput_max':>8} "
      f"{'latavg_med':>10} {'latmin':>7} {'latmax':>7} {'corrupt':>7}")
print("-" * 90)
for ipc in IPCS:
    samples = []
    for r in range(N):
        s = run_one(ipc)
        if s:
            samples.append(s)
    if not samples:
        print(f"{ipc:6}  FAILED (no valid samples)")
        continue
    tputs  = [s["tput"]    for s in samples]
    lavg   = [s["lat_avg"] for s in samples]
    lmin   = [s["lat_min"] for s in samples]
    lmax   = [s["lat_max"] for s in samples]
    cor    = sum(s["corrupt"] for s in samples)
    rows.append({
        "ipc": ipc, "reps": len(samples),
        "tput_median": round(statistics.median(tputs), 2),
        "tput_mean":   round(statistics.mean(tputs), 2),
        "tput_min":    round(min(tputs), 2),
        "tput_max":    round(max(tputs), 2),
        "latavg_median": int(statistics.median(lavg)),
        "latmin_min":     min(lmin),
        "latmax_max":     max(lmax),
        "corrupt_total":  cor,
    })
    r = rows[-1]
    print(f"{r['ipc']:6} {r['reps']:>4} {r['tput_median']:>9.2f} {r['tput_mean']:>9.2f} "
          f"{r['tput_min']:>8.2f} {r['tput_max']:>8.2f} {r['latavg_median']:>10} "
          f"{r['latmin_min']:>7} {r['latmax_max']:>7} {r['corrupt_total']:>7}")

# 写 CSV
csv_path = "../data/ipc_compare.csv"
with open(csv_path, "w", newline="") as f:
    w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
    w.writeheader()
    w.writerows(rows)
print(f"\nCSV -> {csv_path}")

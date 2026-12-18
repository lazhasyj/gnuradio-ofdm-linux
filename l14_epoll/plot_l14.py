#!/usr/bin/env python3
"""
plot_l14.py —— Level 14 结果可视化
三子图:
  (a) select/poll/epoll: STATUS 延迟随并发数 (avg/P95)
  (b) select/poll/epoll: 吞吐率 (req/s) 随并发数
  (c) 服务器 CPU% 随并发数 + 正确性说明 (所有模式 BER = 基线 6.164e-05)
输出: ../data/l14_io_compare.png
"""
import os
import sys
import csv

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "..", "data")
OUT = os.path.join(DATA, "l14_io_compare.png")

sys.path.insert(0, os.path.join(HERE, ".."))
from plot_setup import setup_font
plt = setup_font()

# ---------- 读数据 ----------
data = {"select": [], "poll": [], "epoll": []}
with open(os.path.join(DATA, "l14_io_compare.csv")) as f:
    for r in csv.DictReader(f):
        row = {"io": r["io"]}
        for k in ("concurrency", "nreq", "tput_rps", "avg_ms", "p50_ms", "p95_ms", "p99_ms", "errs", "cpu_pct"):
            row[k] = float(r[k])
        data[row["io"]].append(row)

style = {
    "select": {"marker": "o", "color": "#4C72B0"},
    "poll":   {"marker": "s", "color": "#DD8452"},
    "epoll":  {"marker": "^", "color": "#55A868"},
}

fig, axes = plt.subplots(1, 3, figsize=(19, 5.5))

# (a) 延迟对比
ax = axes[0]
for io in ("select", "poll", "epoll"):
    rows = sorted(data[io], key=lambda x: x["concurrency"])
    cc = [int(r["concurrency"]) for r in rows]
    ax.plot(cc, [r["avg_ms"] for r in rows], style[io]["marker"] + "-",
            color=style[io]["color"], label="%s 平均" % io, linewidth=2)
    ax.plot(cc, [r["p95_ms"] for r in rows], style[io]["marker"] + "--",
            color=style[io]["color"], label="%s P95" % io, alpha=0.6)
ax.set_xlabel("并发客户端数")
ax.set_ylabel("STATUS 响应延迟 (ms)")
ax.set_title("(a) select / poll / epoll: 控制命令延迟", fontsize=13)
ax.legend(fontsize=9, loc="upper left")
ax.grid(True, alpha=0.3)
ax.set_xscale("log")
ax.set_xticks([1, 10, 50, 100, 200, 500])
ax.set_xticklabels(["1", "10", "50", "100", "200", "500"])

# (b) 吞吐对比
ax = axes[1]
for io in ("select", "poll", "epoll"):
    rows = sorted(data[io], key=lambda x: x["concurrency"])
    cc = [int(r["concurrency"]) for r in rows]
    ax.plot(cc, [r["tput_rps"] for r in rows], style[io]["marker"] + "-",
            color=style[io]["color"], label=io, linewidth=2)
ax.set_xlabel("并发客户端数")
ax.set_ylabel("吞吐率 (STATUS 请求 / 秒)")
ax.set_title("(b) select / poll / epoll: 吞吐率对比", fontsize=13)
ax.legend(fontsize=9, loc="upper left")
ax.grid(True, alpha=0.3)
ax.set_xscale("log")
ax.set_xticks([1, 10, 50, 100, 200, 500])
ax.set_xticklabels(["1", "10", "50", "100", "200", "500"])

# (c) CPU 对比 + 正确性说明
ax = axes[2]
for io in ("select", "poll", "epoll"):
    rows = sorted(data[io], key=lambda x: x["concurrency"])
    cc = [int(r["concurrency"]) for r in rows]
    ax.plot(cc, [r["cpu_pct"] for r in rows], style[io]["marker"] + "-",
            color=style[io]["color"], label=io, linewidth=2)
ax.set_xlabel("并发客户端数")
ax.set_ylabel("服务器 CPU (%)")
ax.set_title("(c) 服务器 CPU 占用 + 正确性确认", fontsize=13)
ax.legend(fontsize=9, loc="upper left")
ax.grid(True, alpha=0.3)
ax.set_xscale("log")
ax.set_xticks([1, 10, 50, 100, 200, 500])
ax.set_xticklabels(["1", "10", "50", "100", "200", "500"])
ax.text(0.5, -0.22,
        "正确性: 三种 IO 模式下 BER 均 = 6.164e-05 (误比特 16 / 比特 259584),\n"
        "与 L4 基线完全一致 —— 事件循环切换未破坏 OFDM 数据",
        transform=ax.transAxes, ha="center", fontsize=9, color="#333",
        bbox=dict(boxstyle="round,pad=0.4", facecolor="#f0f0f0", edgecolor="#ccc"))

fig.suptitle("项目2 Level 14: epoll 高并发数据服务 —— select / poll / epoll 实测对比", fontsize=15, y=1.02)
plt.tight_layout()
plt.savefig(OUT, dpi=130, bbox_inches="tight")
print("saved", OUT, "exists=", os.path.exists(OUT))

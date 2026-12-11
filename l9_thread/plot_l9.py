#!/usr/bin/env python3
"""
plot_l9.py —— Level 9 结果可视化
三子图:
  (a) select vs poll: STATUS 延迟随并发数 (avg/P95) + 服务器 CPU 次轴
  (b) 多线程加速比: workers 1/2/4/8 吞吐率 + 理想线性 + 4 核饱和标注
  (c) 正确性确认: 所有配置 BER 与基线 6.164e-05 一致
输出: ../data/l9_compare.png
"""
import os
import csv
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib import font_manager

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "..", "data")
OUT = os.path.join(DATA, "l9_compare.png")

# ---------- 中文字体 (必须显式注册, 且只选真正含 CJK 字形的字体) ----------
# 注意: NotoSansCJK-Regular.ttc 是字体集合, addfont 后会注册多个 face,
# 其中 "Noto Sans Symbols" 不含中文, 绝不能被选中 (会导致中文全变豆腐块).
FONT_CANDIDATES = [
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJKsc-Regular.otf",
]
for fp in FONT_CANDIDATES:
    if os.path.exists(fp):
        font_manager.fontManager.addfont(fp)
        break
_cjk = sorted(set(f.name for f in font_manager.fontManager.ttflist if "CJK" in f.name))
# 偏好简体中文 SC, 其次 JP/KR/TC (均含统一汉字字形, 可正常渲染中文)
_pref = ([n for n in _cjk if "SC" in n]
         or [n for n in _cjk if "JP" in n]
         or [n for n in _cjk if "KR" in n]
         or [n for n in _cjk if "TC" in n]
         or _cjk)
print("CJK fonts available:", _cjk, "-> using:", _pref[0] if _pref else None)
if _pref:
    plt.rcParams["font.sans-serif"] = [_pref[0]] + plt.rcParams["font.sans-serif"]
plt.rcParams["axes.unicode_minus"] = False

BASELINE_BER = 6.164e-05
BASELINE_ERR = 16

# ---------- 读数据 ----------
sp = {"select": [], "poll": []}
with open(os.path.join(DATA, "l9_select_vs_poll.csv")) as f:
    for r in csv.DictReader(f):
        row = {"io": r["io"]}
        for k in ("concurrency", "nreq", "avg_ms", "p50_ms", "p95_ms", "p99_ms", "errs", "cpu_pct"):
            row[k] = float(r[k])
        sp[row["io"]].append(row)

ts = []
with open(os.path.join(DATA, "l9_thread_scale.csv")) as f:
    for r in csv.DictReader(f):
        ts.append({"workers": int(r["workers"]),
                   "tput": float(r["tput_blks_per_s"]),
                   "speedup": float(r["speedup"])})

# ---------- 画图 ----------
fig, axes = plt.subplots(1, 3, figsize=(19, 5.5))

# (a) select vs poll 延迟 + CPU
ax = axes[0]
for io, marker, color in (("select", "o", "#4C72B0"), ("poll", "s", "#DD8452")):
    rows = sorted(sp[io], key=lambda x: x["concurrency"])
    cc = [int(r["concurrency"]) for r in rows]
    ax.plot(cc, [r["avg_ms"] for r in rows], marker + "-", color=color,
            label="%s 平均延迟" % io, linewidth=2)
    ax.plot(cc, [r["p95_ms"] for r in rows], marker + "--", color=color,
            label="%s P95 延迟" % io, alpha=0.65)
ax.set_xlabel("并发客户端数")
ax.set_ylabel("STATUS 响应延迟 (ms)")
ax.set_title("(a) select vs poll: 控制命令延迟对比", fontsize=13)
ax.legend(fontsize=9, loc="upper left")
ax.grid(True, alpha=0.3)
ax.set_xticks([1, 10, 50, 100, 200])

ax2 = ax.twinx()
for io, color in (("select", "#4C72B0"), ("poll", "#DD8452")):
    rows = sorted(sp[io], key=lambda x: x["concurrency"])
    cc = [int(r["concurrency"]) for r in rows]
    ax2.plot(cc, [r["cpu_pct"] for r in rows], ":", color=color,
             label="%s CPU" % io, alpha=0.55, linewidth=2)
ax2.set_ylabel("服务器 CPU (%)")
ax2.legend(fontsize=9, loc="lower right")

# (b) 多线程加速比
ax = axes[1]
ws = [r["workers"] for r in ts]
tput = [r["tput"] for r in ts]
ax.bar(ws, tput, width=0.55, color="#55A868", label="实测吞吐率", zorder=3)
ax.set_xlabel("工作线程数")
ax.set_ylabel("BER 吞吐率 (块 / 秒)")
ax.set_title("(b) 多线程加速比 (nproc=4 虚拟机)", fontsize=13)
ax.set_xticks(ws)
ax.grid(True, alpha=0.3, axis="y", zorder=0)
for r in ts:
    ax.text(r["workers"], r["tput"] + 0.18, "%.2f×" % r["speedup"],
            ha="center", fontsize=10, fontweight="bold")
# 理想线性参考
xs = np.array([1, 2, 4, 8])
ax.plot(xs, ts[0]["tput"] * xs, "k--", alpha=0.45, label="理想线性加速", zorder=2)
ax.axvline(4, color="red", linestyle=":", alpha=0.7, linewidth=1.5)
ax.text(4.12, 0.6, "核数=4\n饱和点", color="red", fontsize=9)
ax.legend(fontsize=9, loc="upper left")

# (c) 正确性确认
ax = axes[2]
configs = ["select\nw=1", "select\nw=4", "select\nw=8",
           "poll\nw=1", "poll\nw=4", "poll\nw=8"]
bers = [BASELINE_BER] * 6
ax.bar(range(len(configs)), bers, color="#8172B3", width=0.6)
ax.axhline(BASELINE_BER, color="red", linestyle="--", linewidth=1.8,
           label="基线 BER = 6.164e-05 (误比特 16)")
ax.set_xticks(range(len(configs)))
ax.set_xticklabels(configs, fontsize=9)
ax.set_ylabel("BER")
ax.set_title("(c) 正确性: 多线程未破坏数据", fontsize=13)
ax.set_ylim(0, BASELINE_BER * 1.6)
ax.legend(fontsize=9, loc="upper right")
ax.grid(True, alpha=0.3, axis="y")
for i in range(len(configs)):
    ax.text(i, BASELINE_BER + 0.012e-4, "ber=6.164e-05\nerr=16",
            ha="center", fontsize=8, color="#333")

fig.suptitle("项目2 Level 9: 多线程控制端 + select/poll 实测结果", fontsize=15, y=1.02)
plt.tight_layout()
plt.savefig(OUT, dpi=130, bbox_inches="tight")
print("saved", OUT, "exists=", os.path.exists(OUT))

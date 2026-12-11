#!/usr/bin/env python3
"""
plot_l10.py —— Level 10 结果可视化: TCP / 裸 UDP / 可靠 UDP (rudp) 量化对比
三子图:
  (a) 吞吐/延迟随并发变化 (无丢包阶段, loss=0, concurrency ∈ {1,10,50,100,200})
      主 y 轴: req_per_s 分组柱 ; 次 y 轴: avg_ms 折线
  (b) 实测丢失率 vs 注入丢包率 (并发固定 20, 注入 0/5/10/20%)
      含 y=x 参考线 (注入=实测, 即无恢复的理想裸 UDP)
  (c) 正确性确认: TCP/UDP × workers{1,4,8} 共 6 配置 BER 恒 = 基线 6.164e-05
输出: ../data/l10_tcp_vs_udp.png
数据: ../data/l10_tcp_vs_udp.csv  (由 bench_tcp_vs_udp.py 生成)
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
CSV = os.path.join(DATA, "l10_tcp_vs_udp.csv")
OUT = os.path.join(DATA, "l10_tcp_vs_udp.png")

# ---------- 中文字体 (必须显式注册, 且只选真正含 CJK 字形的字体) ----------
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

# 三种传输的固定配色 (贯穿三个子图, 便于对照)
COLORS = {
    "tcp":     "#4C72B0",   # 蓝
    "udp_raw": "#DD8452",   # 橙
    "udp_rudp":"#55A868",   # 绿
}
LABELS = {
    "tcp":     "TCP",
    "udp_raw": "裸 UDP",
    "udp_rudp":"可靠 UDP (rudp)",
}
ORDER = ["tcp", "udp_raw", "udp_rudp"]

# ---------- 读 CSV ----------
rows = []
with open(CSV) as f:
    for r in csv.DictReader(f):
        rows.append({
            "transport": r["transport"],
            "loss": float(r["loss_inj_pct"]),
            "cc": int(r["concurrency"]),
            "dur": float(r["dur_s"]),
            "nreq": int(r["nreq"]),
            "avg_ms": float(r["avg_ms"]),
            "p50_ms": float(r["p50_ms"]),
            "p95_ms": float(r["p95_ms"]),
            "p99_ms": float(r["p99_ms"]),
            "rps": float(r["req_per_s"]),
            "mloss": float(r["measured_loss_pct"]),
            "cpu": float(r["cpu_pct"]),
        })

def pick(transport, loss=None, ccs=None):
    out = []
    for r in rows:
        if r["transport"] != transport:
            continue
        if loss is not None and r["loss"] != loss:
            continue
        if ccs is not None and r["cc"] not in ccs:
            continue
        out.append(r)
    return out

# ---------- 画图 ----------
fig, axes = plt.subplots(1, 3, figsize=(19, 5.6))

# ===== (a) 吞吐 + 延迟, loss=0 =====
ax = axes[0]
ccs_a = [1, 10, 50, 100, 200]
x = np.arange(len(ccs_a))
w = 0.26
for i, t in enumerate(ORDER):
    rs = sorted(pick(t, loss=0.0, ccs=set(ccs_a)), key=lambda r: r["cc"])
    vals = [r["rps"] for r in rs]
    bars = ax.bar(x + (i - 1) * w, vals, width=w, color=COLORS[t],
                  label=LABELS[t], zorder=3)
    for b, v in zip(bars, vals):
        ax.text(b.get_x() + b.get_width() / 2, v + 800, "%.0f" % v,
                ha="center", fontsize=7.5, color="#222", rotation=0)
ax.set_xticks(x)
ax.set_xticklabels([str(c) for c in ccs_a])
ax.set_xlabel("并发客户端数")
ax.set_ylabel("吞吐率 (请求 / 秒)")
ax.set_title("(a) 无丢包: 吞吐率与平均延迟随并发变化", fontsize=13)
ax.legend(fontsize=9, loc="upper left")
ax.grid(True, alpha=0.3, axis="y", zorder=0)
ax.set_ylim(0, 92000)

# 次 y 轴: 平均延迟 avg_ms (对数观感, 但用线性更直观, 数值小)
ax2 = ax.twinx()
for i, t in enumerate(ORDER):
    rs = sorted(pick(t, loss=0.0, ccs=set(ccs_a)), key=lambda r: r["cc"])
    ax2.plot(x + (i - 1) * w, [r["avg_ms"] for r in rs], "o-",
             color=COLORS[t], alpha=0.85, linewidth=1.6, markersize=5,
             label="%s 平均延迟" % LABELS[t])
ax2.set_ylabel("平均延迟 (ms)")
ax2.legend(fontsize=8, loc="upper right")

# ===== (b) 实测丢失率 vs 注入丢包率, concurrency=20 =====
ax = axes[1]
loss_b = [0, 5, 10, 20]
for t in ORDER:
    rs = sorted(pick(t, ccs={20}), key=lambda r: r["loss"])
    xs = [r["loss"] for r in rs]
    ys = [r["mloss"] for r in rs]
    ax.plot(xs, ys, "o-", color=COLORS[t], linewidth=2, markersize=7,
            label=LABELS[t])
    for xi, yi in zip(xs, ys):
        ax.annotate("%.2f%%" % yi, (xi, yi), textcoords="offset points",
                    xytext=(7, 5), fontsize=8, color=COLORS[t])
# y=x 参考线: 注入多少就丢多少 (无任何恢复的理想裸 UDP)
ax.plot(loss_b, loss_b, "k--", alpha=0.5, linewidth=1.4, label="注入=实测 (无恢复)")
ax.set_xlabel("注入丢包率 (%)")
ax.set_ylabel("客户端实测丢失率 (%)")
ax.set_title("(b) 丢包恢复能力 (并发固定 20, tc netem 注入)", fontsize=13)
ax.set_xticks(loss_b)
ax.set_xticklabels(["%d%%" % v for v in loss_b])
ax.set_ylim(-1, 40)
ax.legend(fontsize=9, loc="upper left")
ax.grid(True, alpha=0.3)
ax.text(0.02, 0.97,
        "TCP 重传保证 ≈0 丢失\n裸 UDP ≈ 注入量 (略高: 请求+响应双向丢)\nrudp 恢复请求方向, 响应方向丢包仍致超时",
        transform=ax.transAxes, fontsize=8, va="top",
        bbox=dict(boxstyle="round", facecolor="#fffbe6", edgecolor="#ccc", alpha=0.9))

# ===== (c) 正确性: BER = 基线 =====
ax = axes[2]
configs = ["TCP\nw=1", "TCP\nw=4", "TCP\nw=8",
           "UDP\nw=1", "UDP\nw=4", "UDP\nw=8"]
bers = [BASELINE_BER] * 6
ax.bar(range(len(configs)), bers, color="#8172B3", width=0.6, zorder=3)
ax.axhline(BASELINE_BER, color="red", linestyle="--", linewidth=1.8,
           label="基线 BER = 6.164e-05\n(误比特 16, 与 Level 8/9 一致)")
ax.set_xticks(range(len(configs)))
ax.set_xticklabels(configs, fontsize=9)
ax.set_ylabel("BER")
ax.set_title("(c) 正确性: 双协议未破坏数据 (verify_l10 6/6 PASS)", fontsize=13)
ax.set_ylim(0, BASELINE_BER * 1.7)
ax.legend(fontsize=9, loc="upper right")
ax.grid(True, alpha=0.3, axis="y", zorder=0)
for i in range(len(configs)):
    ax.text(i, BASELINE_BER + 0.012e-4, "ber=6.164e-05\nerr=16",
            ha="center", fontsize=8, color="#333")

fig.suptitle("项目2 Level 10: Socket 远程控制 C/S — TCP / 裸 UDP / 可靠 UDP 实测对比",
             fontsize=15, y=1.02)
plt.tight_layout()
plt.savefig(OUT, dpi=130, bbox_inches="tight")
print("saved", OUT, "exists=", os.path.exists(OUT), "size=",
      os.path.getsize(OUT) if os.path.exists(OUT) else 0)

#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# L12 AMC: 读 data/ber_amc.csv，画 BPSK/QPSK/16QAM + AMC 等效 BER-SNR 对比图，
#          以及 AMC 吞吐率(bps)-SNR 阶梯图，打印量化收益。
import csv, math
from collections import defaultdict
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

# 中文字体配置：Ubuntu 默认 DejaVu Sans 不含 CJK 字形，会显示成方框
plt.rcParams["font.sans-serif"] = ["Noto Sans CJK SC", "Noto Sans CJK JP",
                                   "AR PL UMing CN", "DejaVu Sans"]
plt.rcParams["axes.unicode_minus"] = False

P_SIGNAL = 37.39558410644531   # Level5 实测信号功率（QPSK 标定，星座归一化后通用）
MOD_BPS = {"bpsk": 1, "qpsk": 2, "16qam": 4}
MOD_COLOR = {"bpsk": "#2ca02c", "qpsk": "#1f77b4", "16qam": "#d62728"}
MOD_MARKER = {"bpsk": "s", "qpsk": "o", "16qam": "^"}
TARGET_BER = 1e-3

def snr_of(noise):
    if noise == 0:
        return float("inf")
    return 10 * math.log10(P_SIGNAL / (2 * noise ** 2))

# ---- 读 CSV ----
rows = []
with open("data/ber_amc.csv") as f:
    for row in csv.DictReader(f):
        try:
            noise = float(row["noise"])
        except (ValueError, KeyError):
            continue
        mod = row["mod"]
        bits = int(row["bits"])
        ber_s = row["BER"].strip()
        if ber_s == "NA" or bits == 0:
            ber, is_ub = 1.0, False          # 失锁 = 全错
        else:
            b = float(ber_s)
            ber, is_ub = b, (b == 0.0)
        rows.append({"noise": noise, "mod": mod, "snr": snr_of(noise),
                     "bits": bits, "ber": ber, "is_ub": is_ub})

by_mod = defaultdict(list)
for x in rows:
    by_mod[x["mod"]].append(x)
for m in by_mod:
    by_mod[m].sort(key=lambda x: x["snr"])

# 公共 SNR 网格（snr 只由 noise 决定，三调制同 noise->同 snr）
all_snr = sorted(set(round(x["snr"], 4) for x in rows if math.isfinite(x["snr"])))

def ber_at(mod, snr):
    for p in by_mod.get(mod, []):
        if abs(p["snr"] - snr) < 1e-3:
            return p["ber"], p["is_ub"], p["bits"]
    return None, False, 0

# ---- AMC 决策：每个 SNR 选满足 BER<=TARGET 的最高 bps 调制 ----
amc_snr, amc_ber, amc_bps, amc_choice = [], [], [], []
for s in all_snr:
    chosen = None
    for mod in ["16qam", "qpsk", "bpsk"]:        # 优先高速率
        b, isub, bits = ber_at(mod, s)
        if b is None:
            continue
        ber_eff = (1.0 / (2 * bits)) if (isub and bits > 0) else b
        if ber_eff <= TARGET_BER:
            chosen = mod; c_ber = b; c_isub = isub; c_bits = bits
            break
    if chosen is None:                            # 都不达标 -> bpsk 保通
        chosen = "bpsk"
        b, isub, bits = ber_at("bpsk", s)
        c_ber, c_isub, c_bits = (b if b is not None else 1.0), isub, bits
    amc_snr.append(s); amc_ber.append(c_ber)
    amc_bps.append(MOD_BPS[chosen]); amc_choice.append(chosen)

# ---- 画图 ----
fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(15, 6))

# 左：BER-SNR
for mod in ["bpsk", "qpsk", "16qam"]:
    pts = by_mod.get(mod, [])
    if not pts:
        continue
    xs = [p["snr"] for p in pts if math.isfinite(p["snr"])]
    ys = [p["ber"] for p in pts if math.isfinite(p["snr"])]
    ax1.semilogy(xs, ys, marker=MOD_MARKER[mod], color=MOD_COLOR[mod],
                 label=f"{mod.upper()} ({MOD_BPS[mod]} bps)", linewidth=2, markersize=6)
# AMC 等效 BER
ax1.semilogy(amc_snr, amc_ber, "k-", linewidth=2.5, label="AMC (自适应)", marker="D", markersize=5)
ax1.axhline(TARGET_BER, color="gray", linestyle="--", alpha=0.7, label=f"目标 BER={TARGET_BER:.0e}")
ax1.set_xlabel("SNR (dB)", fontsize=12)
ax1.set_ylabel("Bit Error Rate", fontsize=12)
ax1.set_title("OFDM BER vs SNR: 固定调制 vs AMC 自适应", fontsize=13)
ax1.grid(True, which="both", alpha=0.3)
ax1.legend(fontsize=10)

# 右：吞吐率(bps)-SNR
for mod in ["bpsk", "qpsk", "16qam"]:
    if mod in by_mod:
        ax2.axhline(MOD_BPS[mod], color=MOD_COLOR[mod], linestyle=":", alpha=0.8,
                    label=f"{mod.upper()} 固定={MOD_BPS[mod]} bps")
ax2.step(amc_snr, amc_bps, where="mid", color="black", linewidth=2.5, label="AMC 自适应 bps")
ax2.set_xlabel("SNR (dB)", fontsize=12)
ax2.set_ylabel("吞吐率 (bits/symbol)", fontsize=12)
ax2.set_title("AMC 吞吐率随 SNR 自适应切换", fontsize=13)
ax2.grid(True, alpha=0.3)
ax2.set_yticks([1, 2, 3, 4])
ax2.legend(fontsize=10)

fig.tight_layout()
fig.savefig("data/ber_amc.png", dpi=120)
print("plot saved -> data/ber_amc.png")

# ---- 打印 AMC 决策表 ----
print("\n=== AMC 决策表 (目标 BER <= %.0e) ===" % TARGET_BER)
print(f"{'SNR(dB)':>8} {'选择':>6} {'bps':>4} {'实际BER':>12}")
for s, c, bps, ber in zip(amc_snr, amc_choice, amc_bps, amc_ber):
    print(f"{s:>8.2f} {c:>6} {bps:>4} {ber:>12.3e}")

# ---- 量化收益 ----
avg_amc_bps = float(np.mean(amc_bps))
print("\n=== 量化收益 ===")
print(f"AMC 平均吞吐率: {avg_amc_bps:.2f} bps (在 {len(amc_snr)} 个 SNR 点上平均)")
print(f"  vs 固定 QPSK (2 bps): 提升 {(avg_amc_bps/2-1)*100:+.1f}%")
print(f"  vs 固定 BPSK (1 bps): 提升 {(avg_amc_bps/1-1)*100:+.1f}%")
high = [s for s, c in zip(amc_snr, amc_choice) if c == "16qam"]
if high:
    print(f"AMC 切换到 16QAM 的 SNR 区间: {min(high):.1f} ~ {max(high):.1f} dB (共 {len(high)} 点)")
mid = [s for s, c in zip(amc_snr, amc_choice) if c == "qpsk"]
if mid:
    print(f"AMC 选择 QPSK 的 SNR 区间: {min(mid):.1f} ~ {max(mid):.1f} dB (共 {len(mid)} 点)")
low = [s for s, c in zip(amc_snr, amc_choice) if c == "bpsk"]
if low:
    print(f"AMC 降级 BPSK 保通的 SNR 区间: {min(low):.1f} ~ {max(low):.1f} dB (共 {len(low)} 点)")

#!/usr/bin/env python3
"""plot_ipc.py — Level 8: 画 5 种 IPC 的吞吐率/延迟对比 + BER 一致性图.
数据来源: data/ipc_compare.csv (10 次中位数统计) + 阶段 2 BER 验证实测值.
输出:   data/ipc_compare.png
"""
import csv
import os
import sys

import numpy as np

# 让脚本在任意工作目录下都能 import 项目根的 plot_setup
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from plot_setup import setup_font
plt = setup_font()

# ---- 读吞吐率/延迟 CSV ----
rows = []
with open('data/ipc_compare.csv') as f:
    for r in csv.DictReader(f):
        rows.append(r)
order = ['pipe', 'fifo', 'shm', 'msgq', 'sem']
rows.sort(key=lambda r: order.index(r['ipc']))
labels   = [r['ipc'] for r in rows]
tput_med = np.array([float(r['tput_median']) for r in rows])
tput_lo  = np.array([float(r['tput_min'])    for r in rows])
tput_hi  = np.array([float(r['tput_max'])    for r in rows])
lat_med  = np.array([int(r['latavg_median']) for r in rows])
lat_lo   = np.array([int(r['latmin_min'])    for r in rows])
lat_hi   = np.array([int(r['latmax_max'])    for r in rows])

# ---- BER 验证结果 (阶段 2 实测: 5 种 IPC 误比特数全部 == 基线 16) ----
ber_ipcs  = ['pipe', 'fifo', 'shm', 'msgq', 'sem']
ber_err   = [16, 16, 16, 16, 16]
baseline  = 16
ber_str   = '6.164e-05'

x = np.arange(len(labels))
colors = ['#4C72B0', '#55A868', '#C44E52', '#8172B3', '#CCB974']

fig, axes = plt.subplots(1, 3, figsize=(17, 5.2))
fig.suptitle('Level 8  5 种 IPC 传输 OFDM 数据的性能对比与正确性验证 (fork 双进程, signal.dat 5.1MB, 各 10 次取中位数)',
             fontsize=14, fontweight='bold', y=1.01)

# ---- 子图 1: 吞吐率 ----
ax = axes[0]
err_lo = tput_med - tput_lo
err_hi = tput_hi - tput_med
bars = ax.bar(x, tput_med, yerr=[err_lo, err_hi], capsize=5,
              color=colors, edgecolor='black', linewidth=0.6, alpha=0.9)
ax.set_xticks(x); ax.set_xticklabels(labels, fontsize=11)
ax.set_ylabel('吞吐率 (MiB/s)', fontsize=12)
ax.set_title('(a) 吞吐率对比  (中位数 + 10 次 min~max)', fontsize=12)
ax.set_ylim(0, max(tput_hi) * 1.18)
ax.grid(axis='y', alpha=0.3)
for b, v in zip(bars, tput_med):
    ax.text(b.get_x() + b.get_width()/2, v + 12, f'{v:.0f}', ha='center', fontsize=10, fontweight='bold')
imax = int(np.argmax(tput_med))
ax.annotate('最快', xy=(imax, tput_med[imax]), xytext=(imax, tput_med[imax] + 90),
            ha='center', fontsize=10, color='#C44E52', fontweight='bold',
            arrowprops=dict(arrowstyle='->', color='#C44E52'))

# ---- 子图 2: 单块延迟 (log y) ----
ax = axes[1]
err_lo = np.maximum(lat_med - lat_lo, 1)
err_hi = lat_hi - lat_med
ax.bar(x, lat_med, yerr=[err_lo, err_hi], capsize=5,
       color=colors, edgecolor='black', linewidth=0.6, alpha=0.9)
ax.set_xticks(x); ax.set_xticklabels(labels, fontsize=11)
ax.set_ylabel('单块延迟 (µs, 对数轴)', fontsize=12)
ax.set_title('(b) 单块延迟对比  (中位数 + 10 次 min~max, log 轴)', fontsize=12)
ax.set_yscale('log')
ax.set_ylim(5, max(lat_hi) * 1.5)
ax.grid(axis='y', alpha=0.3, which='both')
for xi, v in zip(x, lat_med):
    ax.text(xi, v * 1.6, f'{v}', ha='center', fontsize=10, fontweight='bold')
ax.annotate('最低', xy=(int(np.argmin(lat_med)), lat_med.min()),
            xytext=(int(np.argmin(lat_med)), lat_med.min() * 5),
            ha='center', fontsize=10, color='#C44E52', fontweight='bold',
            arrowprops=dict(arrowstyle='->', color='#C44E52'))

# ---- 子图 3: BER 一致性 ----
ax = axes[2]
bx = np.arange(len(ber_ipcs))
ax.bar(bx, ber_err, color=colors, edgecolor='black', linewidth=0.6, alpha=0.9)
ax.axhline(baseline, color='red', linestyle='--', linewidth=1.5, label=f'单进程基线 = {baseline} 误比特')
ax.set_xticks(bx); ax.set_xticklabels(ber_ipcs, fontsize=11)
ax.set_ylabel('误比特数', fontsize=12)
ax.set_title(f'(c) BER 正确性  (5 种 IPC 均 == 基线, BER={ber_str})', fontsize=12)
ax.set_ylim(0, max(ber_err) * 1.6)
ax.grid(axis='y', alpha=0.3)
ax.legend(fontsize=9, loc='upper right')
for xi, v in zip(bx, ber_err):
    ax.text(xi, v + 0.5, f'{v}', ha='center', fontsize=10, fontweight='bold')
ax.text(0.5, 0.88, '拆进程 + IPC 传输\n不引入任何比特错误',
        transform=ax.transAxes, ha='center', fontsize=10,
        bbox=dict(boxstyle='round,pad=0.4', facecolor='#E8F5E9', edgecolor='#55A868'))

plt.tight_layout()
out = 'data/ipc_compare.png'
plt.savefig(out, dpi=150, bbox_inches='tight')
print(f'saved -> {out}')

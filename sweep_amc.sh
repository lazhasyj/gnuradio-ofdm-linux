#!/usr/bin/env bash
# L12 AMC sweep: BPSK / QPSK / 16QAM 三调制 × 多噪声点 -> data/ber_amc.csv
cd /home/lazha/linux--learning/xiangmu/gnuradio_ofdm

# 清理旧数据（备份）
[ -f data/ber_amc.csv ] && mv data/ber_amc.csv data/ber_amc.csv.bak_$(date +%s)

SECS=60
NOISE_LIST="0.1 0.15 0.2 0.25 0.28 0.3 0.32 0.35 0.38 0.4 0.45 0.5 0.6 0.7 0.8 0.85 0.88 0.90 0.92 0.94 0.96 0.98 1.00 1.05"
MODS="16qam qpsk bpsk"

echo "=== L12 AMC sweep start ==="
date
echo "mods=$MODS"
echo "noise points: $(echo $NOISE_LIST | wc -w)"
echo "seconds/point=$SECS"
echo "estimated: $(echo $NOISE_LIST | wc -w) points * 3 mods * $SECS s"

for mod in $MODS; do
  for nv in $NOISE_LIST; do
    echo "### mod=$mod noise=$nv ${SECS}s"
    sleep $SECS | python3 -u modified/rx_ofdm_amc.py --mod $mod --noise-voltage $nv > /tmp/amc_${mod}_${nv}.log 2>&1
    python3 ber_calc_amc.py "$nv" "$mod"
  done
done

date
echo "=== sweep done, plotting ==="
python3 plot_amc.py
echo "=== ALL DONE ==="
ls -la data/ber_amc.csv data/ber_amc.png

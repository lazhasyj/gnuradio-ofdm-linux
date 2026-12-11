#!/usr/bin/env bash
# L12 AMC 补充扫参：低 SNR 段（高 noise），只跑 QPSK + BPSK，追加到现有 data/ber_amc.csv
# 目的：让 QPSK 破 1e-3 门限，迫使 AMC 降到 BPSK，补全三档切换对比
cd /home/lazha/linux--learning/xiangmu/gnuradio_ofdm

SECS=60
NOISE_LIST="1.08 1.10 1.15 1.20 1.25 1.30 1.40 1.50 1.60"
MODS="qpsk bpsk"

echo "=== L12 AMC low-SNR supplement start ==="
date
echo "mods=$MODS  points=$(echo $NOISE_LIST | wc -w)  secs/point=$SECS"
echo "appending to existing data/ber_amc.csv ($(wc -l < data/ber_amc.csv) lines currently)"

for mod in $MODS; do
  for nv in $NOISE_LIST; do
    echo "### mod=$mod noise=$nv ${SECS}s"
    sleep $SECS | python3 -u modified/rx_ofdm_amc.py --mod $mod --noise-voltage $nv > /tmp/amc_${mod}_${nv}.log 2>&1
    python3 ber_calc_amc.py "$nv" "$mod"
  done
done

date
echo "=== supplement done, re-plotting ==="
python3 plot_amc.py
echo "=== ALL DONE ==="
ls -la data/ber_amc.csv data/ber_amc.png

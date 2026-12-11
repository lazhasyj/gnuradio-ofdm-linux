#!/usr/bin/env bash
cd /home/lazha/linux--learning/xiangmu/gnuradio_ofdm
rm -f data/ber_sweep.csv
echo "=== formal sweep 60s/point ==="
date
for nv in 0 0.5 0.80 0.82 0.84 0.86 0.88 0.90 0.92 0.94 0.96 0.98 1.00 1.02 1.05; do
  echo "### sweep noise=$nv 60s"
  sleep 60 | python3 -u modified/rx_ofdm.py --noise-voltage $nv > /tmp/sweep_$nv.log 2>&1
  python3 ber_calc.py $nv
done
date
echo "=== plotting ==="
python3 plot_ber.py
echo "=== ALL DONE ==="
ls -la data/ber_vs_snr.png data/ber_vs_snr.csv
#!/usr/bin/env bash
cd /home/lazha/linux--learning/xiangmu/gnuradio_ofdm
echo "=== backup current 25s data ==="
cp -v data/ber_sweep.csv data/archive/ber_sweep_25s_backup.csv
cp -v data/ber_vs_snr.csv data/archive/ber_vs_snr_25s_backup.csv
cp -v data/ber_vs_snr.png data/archive/ber_vs_snr_25s_backup.png
rm -f data/ber_sweep.csv
echo "=== verify argparse ==="
python3 modified/rx_ofdm.py --help 2>&1 | grep -i noise || echo "WARN: --noise-voltage not found in help"
echo "=== probe high-noise (30s each) ==="
date
for nv in 1.06 1.09 1.12 1.15 1.20; do
  echo "### probe noise=$nv"
  sleep 30 | python3 -u modified/rx_ofdm.py --noise-voltage $nv > /tmp/probe_$nv.log 2>&1
  python3 ber_calc.py $nv
done
date
echo "=== PROBE DONE ==="
cat data/ber_sweep.csv
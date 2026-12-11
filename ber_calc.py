import sys, os, csv
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view

tx = np.fromfile('data/ber_tx.dat', dtype=np.uint8)
rx = np.fromfile('data/ber_rx.dat', dtype=np.uint8)
PERIOD = 1000; PKT = 96
ref = tx[:2*PERIOD]
refw = sliding_window_view(ref, PKT)

label = sys.argv[1] if len(sys.argv) > 1 else '?'

def log(npkts, bits, err, stride=100, phase=0, note=''):
    ber = err/bits if bits else float('nan')
    print(f'[噪声={label}] {note}步长={stride}B 相位={phase} 有效包={npkts} '
          f'比特={bits} 误比特={err} BER={ber:.3e}' if bits else
          f'[噪声={label}] {note}无有效数据 (rx仅{len(rx)}字节，接收机可能失锁)')
    csv_path = 'data/ber_sweep.csv'
    write_header = not os.path.exists(csv_path)
    with open(csv_path, 'a', newline='') as f:
        w = csv.writer(f)
        if write_header:
            w.writerow(['noise','stride','phase','packets','bits','err_bits','BER'])
        w.writerow([label, stride, phase, npkts, bits, err,
                    f'{ber:.3e}' if bits else 'NA'])

# rx 过短 -> 接收机失锁
if len(rx) < PKT:
    log(0, 0, 0, note=f'rx仅{len(rx)}字节，'); sys.exit(0)

def best_match(blk):
    s = np.sum(refw == blk, axis=1)
    return int(s.max()), int(s.argmax())

# 1) 检测步长
seg = rx[:min(1500, len(rx))]
stride = 100
if len(seg) > PKT:
    rxw = sliding_window_view(seg, PKT)
    scores = np.zeros(len(seg)-PKT+1, dtype=np.int32)
    for roff in range(len(ref)-PKT+1):
        scores = np.maximum(scores, np.sum(rxw == ref[roff:roff+PKT], axis=1))
    peaks = [i for i in range(1, len(scores)-1)
             if scores[i] >= 60 and scores[i] >= scores[i-1] and scores[i] >= scores[i+1]]
    if len(peaks) >= 2:
        diffs = np.diff(peaks)
        vals, cnts = np.unique(diffs, return_counts=True)
        stride = int(vals[np.argmax(cnts)])
    if not (80 <= stride <= 120):
        stride = 100

# 2) 暴力搜相位
best_phase = 0; best_avg = -1
for phase in range(stride):
    tot = 0; cnt = 0; o = phase
    while o + PKT <= len(rx):
        m, _ = best_match(rx[o:o+PKT])
        if m < 40: break
        tot += m; cnt += 1; o += stride
    if cnt > 0 and tot/cnt > best_avg:
        best_avg = tot/cnt; best_phase = phase

# 3) 算 BER
total_bits = 0; total_err = 0; npkts = 0
o = best_phase
while o + PKT <= len(rx):
    blk = rx[o:o+PKT]
    m, off = best_match(blk)
    if m < 40: break
    total_err += int(np.sum(np.unpackbits(blk ^ ref[off:off+PKT])))
    total_bits += PKT*8; npkts += 1; o += stride

log(npkts, total_bits, total_err, stride, best_phase)

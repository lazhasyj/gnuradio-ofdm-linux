#!/usr/bin/env python3
"""ZMQ SUB receiver: subscribes to rx demod bytes from flowgraph, computes BER in real-time.
Reuses the packet-alignment algorithm from ber_calc.py. Run from project root (needs data/ber_tx.dat)."""
import sys, time, zmq
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view

DURATION = int(sys.argv[1]) if len(sys.argv) > 1 else 30
LABEL = sys.argv[2] if len(sys.argv) > 2 else "zmq"

ctx = zmq.Context()
sub = ctx.socket(zmq.SUB)
sub.connect("tcp://127.0.0.1:5555")
sub.setsockopt(zmq.SUBSCRIBE, b"")
sub.setsockopt(zmq.RCVTIMEO, 2000)

tx = np.fromfile("data/ber_tx.dat", dtype=np.uint8)
PERIOD, PKT = 1000, 96
ref = tx[:2 * PERIOD]
refw = sliding_window_view(ref, PKT)

def best_match(blk):
    s = np.sum(refw == blk, axis=1)
    return int(s.max()), int(s.argmax())

chunks, nbytes, t0 = [], 0, time.time()
print(f"[zmq_rx] listening tcp://127.0.0.1:5555 for {DURATION}s (label={LABEL}) ...", flush=True)
while time.time() - t0 < DURATION:
    try:
        data = sub.recv()
        chunks.append(data)
        nbytes += len(data)
        if len(chunks) % 20 == 0:
            print(f"  received {nbytes} bytes ({len(chunks)} msgs)", flush=True)
    except zmq.Again:
        continue
elapsed = time.time() - t0
print(f"[zmq_rx] done: {nbytes} bytes in {elapsed:.1f}s", flush=True)
sub.close(); ctx.term()

if nbytes < PKT:
    print(f"[zmq_rx] too few bytes ({nbytes}), skip BER"); sys.exit(0)

rx = np.frombuffer(b"".join(chunks), dtype=np.uint8)

# stride detection (reuse ber_calc logic with sanity fallback)
stride = 100
seg = rx[:min(1500, len(rx))]
if len(seg) > PKT:
    rxw = sliding_window_view(seg, PKT)
    scores = np.zeros(len(seg) - PKT + 1, dtype=np.int32)
    for roff in range(len(ref) - PKT + 1):
        scores = np.maximum(scores, np.sum(rxw == ref[roff:roff + PKT], axis=1))
    peaks = [i for i in range(1, len(scores) - 1) if scores[i] >= 60 and scores[i] >= scores[i - 1] and scores[i] >= scores[i + 1]]
    if len(peaks) >= 2:
        diffs = np.diff(peaks)
        vals, cnts = np.unique(diffs, return_counts=True)
        stride = int(vals[np.argmax(cnts)])
    if not (80 <= stride <= 120):
        stride = 100

# phase search
best_phase, best_avg = 0, -1.0
for phase in range(stride):
    tot, cnt, o = 0, 0, phase
    while o + PKT <= len(rx):
        m, _ = best_match(rx[o:o + PKT])
        if m < 40: break
        tot += m; cnt += 1; o += stride
    if cnt > 0 and tot / cnt > best_avg:
        best_avg = tot / cnt; best_phase = phase

# BER
total_bits = total_err = npkts = 0
o = best_phase
while o + PKT <= len(rx):
    blk = rx[o:o + PKT]
    m, off = best_match(blk)
    if m < 40: break
    total_err += int(np.sum(np.unpackbits(blk ^ ref[off:off + PKT])))
    total_bits += PKT * 8; npkts += 1; o += stride

if total_bits:
    ber = total_err / total_bits
    print(f"[zmq_rx] label={LABEL} stride={stride} phase={best_phase} pkts={npkts} bits={total_bits} err={total_err} BER={ber:.3e}")
else:
    print(f"[zmq_rx] label={LABEL} no valid packets decoded")

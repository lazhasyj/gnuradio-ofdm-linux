import csv, math
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

P_SIGNAL = 37.39558410644531

rows = []
with open("data/ber_sweep.csv") as f:
    reader = csv.reader(f)
    first = next(reader, None)
    if first and first[0] == "noise":
        pass
    else:
        rows.append(first)
    for r in reader:
        rows.append(r)

data = []
for r in rows:
    if len(r) < 7:
        continue
    noise = float(r[0])
    packets = int(r[3]); bits = int(r[4]); err = int(r[5])
    ber_str = r[6].strip()
    if ber_str == "NA" or bits == 0:
        continue
    ber = float(ber_str)
    if noise == 0:
        snr = float("inf")
    else:
        snr = 10 * math.log10(P_SIGNAL / (2 * noise**2))
    data.append((noise, snr, bits, err, ber))

data.sort(key=lambda x: x[0])

with open("data/ber_vs_snr.csv", "w", newline="") as f:
    w = csv.writer(f)
    w.writerow(["noise_voltage","SNR_dB","bits","err_bits","BER","BER_plot","is_upper_bound"])
    for noise, snr, bits, err, ber in data:
        if ber == 0:
            plot = 1.0/(2*bits) if bits > 0 else 1e-6
            isub = 1
        else:
            plot = ber; isub = 0
        snr_s = f"{snr:.2f}" if math.isfinite(snr) else "inf"
        w.writerow([noise, snr_s, bits, err, f"{ber:.3e}", f"{plot:.3e}", isub])

meas = [(snr, ber) for noise,snr,bits,err,ber in data if ber > 0 and math.isfinite(snr)]
ub = [(snr, 1.0/(2*bits)) for noise,snr,bits,err,ber in data if ber == 0 and bits > 0]

fig, ax = plt.subplots(figsize=(9,6))
if meas:
    xs, ys = zip(*meas)
    ax.semilogy(xs, ys, "o-", color="#1f77b4", label="Measured BER", markersize=8, linewidth=2)
if ub:
    xs, ys = zip(*sorted(ub))
    ax.semilogy(xs, ys, "v", color="#2ca02c", label="Upper bound (0 bit errors)", markersize=10)
ax.set_xlabel("SNR (dB)", fontsize=13)
ax.set_ylabel("Bit Error Rate (BER)", fontsize=13)
ax.set_title("OFDM BER vs SNR | QPSK payload, AWGN, attenuator x0.5", fontsize=14)
ax.grid(True, which="both", alpha=0.3)
ax.legend(fontsize=12)
fig.tight_layout()
fig.savefig("data/ber_vs_snr.png", dpi=120)
print("plot saved. measured:", len(meas), "upper-bound:", len(ub))
for noise,snr,bits,err,ber in data:
    snr_s = f"{snr:.2f}" if math.isfinite(snr) else "inf"
    print(f"noise={noise:<6} SNR={snr_s:>7} bits={bits:<7} err={err:<5} BER={ber:.3e}")
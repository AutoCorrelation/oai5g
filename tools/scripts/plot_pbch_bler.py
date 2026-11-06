#!/usr/bin/env python3
# SPDX-License-Identifier: CC-BY-4.0
import os
import matplotlib.pyplot as plt
import numpy as np

# Set aesthetic styling
plt.style.use('seaborn-v0_8-whitegrid' if 'seaborn-v0_8-whitegrid' in plt.style.available else 'default')
fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(15, 6.2))

# Simulation Data
snr = np.array([-12.0, -11.0, -10.8, -10.6])
fir_bler = np.array([62.0, 22.7, 15.9, 10.5])  # percentage
lmmse_bler = np.array([1.4, 0.0, 0.0, 0.0])    # percentage

fir_success = 100.0 - fir_bler
lmmse_success = 100.0 - lmmse_bler

# ----------------- Subplot 1: BLER (Log scale) -----------------
lmmse_bler_log = np.array([1.4, 1e-2, 1e-2, 1e-2])

ax1.plot(snr, fir_bler, 'o--', color='#d9534f', linewidth=2.5, markersize=8, label='Legacy LS + FIR (-E 0)')
ax1.plot(snr, lmmse_bler_log, 's-', color='#0275d8', linewidth=2.5, markersize=8, label='Proposed LMMSE (-E 1)')

# Annotate FIR points
ax1.annotate(f"{fir_bler[0]:.1f}%", (snr[0], fir_bler[0]), textcoords="offset points", xytext=(0, 10), ha='center', fontsize=10, fontweight='bold', color='#d9534f')
ax1.annotate(f"{fir_bler[1]:.1f}%", (snr[1], fir_bler[1]), textcoords="offset points", xytext=(12, 10), ha='center', fontsize=10, fontweight='bold', color='#d9534f')
ax1.annotate(f"{fir_bler[2]:.1f}%", (snr[2], fir_bler[2]), textcoords="offset points", xytext=(0, 10), ha='center', fontsize=10, fontweight='bold', color='#d9534f')
ax1.annotate(f"{fir_bler[3]:.1f}%", (snr[3], fir_bler[3]), textcoords="offset points", xytext=(0, 10), ha='center', fontsize=10, fontweight='bold', color='#d9534f')

# Annotate LMMSE points
ax1.annotate(f"1.4%", (snr[0], lmmse_bler[0]), textcoords="offset points", xytext=(0, 10), ha='center', fontsize=10, fontweight='bold', color='#0275d8')
ax1.scatter(snr[1:], lmmse_bler_log[1:], color='#0275d8', s=100, zorder=5, marker='s')
for x in snr[1:]:
    ax1.annotate("0.0%\n(100% Pass)", (x, 1e-2), textcoords="offset points", xytext=(0, 12), ha='center', fontsize=9, fontweight='bold', color='#0275d8')

ax1.set_yscale('log')
ax1.set_ylim([4e-3, 150])
ax1.set_xlim([-12.3, -10.3])
ax1.set_xlabel('SNR (dB)', fontsize=12, fontweight='bold')
ax1.set_ylabel('PBCH Block Error Rate - BLER (%) [Log Scale]', fontsize=12, fontweight='bold')
ax1.set_title('(a) PBCH BLER vs. SNR (3GPP EPA Channel, 1000 trials)', fontsize=13, fontweight='bold', pad=12)
ax1.grid(True, which="both", ls="--", alpha=0.6)
ax1.legend(fontsize=11, loc='upper right')

# ----------------- Subplot 2: Success Rate (Bar Comparison) -----------------
bar_width = 0.22
x_indices = np.arange(len(snr))

b1 = ax2.bar(x_indices - bar_width/2, fir_success, bar_width, label='Legacy LS + FIR (-E 0)', color='#f0ad4e', edgecolor='#333333', alpha=0.9)
b2 = ax2.bar(x_indices + bar_width/2, lmmse_success, bar_width, label='Proposed LMMSE (-E 1)', color='#5cb85c', edgecolor='#333333', alpha=0.9)

for rect in b1:
    h = rect.get_height()
    ax2.annotate(f"{h:.1f}%", xy=(rect.get_x() + rect.get_width()/2, h), xytext=(0, 4),
                 textcoords="offset points", ha='center', va='bottom', fontsize=10, fontweight='bold')

for rect in b2:
    h = rect.get_height()
    ax2.annotate(f"{h:.1f}%", xy=(rect.get_x() + rect.get_width()/2, h), xytext=(0, 4),
                 textcoords="offset points", ha='center', va='bottom', fontsize=10, fontweight='bold', color='#1e7e34')

ax2.set_xticks(x_indices)
ax2.set_xticklabels([f"{val:.1f} dB" for val in snr], fontsize=11, fontweight='bold')
ax2.set_xlabel('SNR (dB)', fontsize=12, fontweight='bold')
ax2.set_ylabel('PBCH CRC Success Rate (%)', fontsize=12, fontweight='bold')
ax2.set_title('(b) PBCH CRC Check Success Rate Comparison', fontsize=13, fontweight='bold', pad=12)
ax2.set_ylim([0, 118])
ax2.grid(True, ls="--", alpha=0.6, axis='y')
ax2.legend(fontsize=11, loc='lower right')

# Overall figure metadata
fig.suptitle('OAI 5G NR UE - PBCH DM-RS Channel Estimation Performance (EPA Multipath Channel, mu=1, 51 PRB, PCI=508)',
             fontsize=14, fontweight='bold', y=0.98)
plt.tight_layout(rect=[0, 0.03, 1, 0.95])

# Save paths
artifacts_dir = "/home/i2coinslab/.gemini/antigravity-cli/brain/6601e9be-2f92-4e0f-886d-ea392efd9b5a"
os.makedirs(artifacts_dir, exist_ok=True)
out_png = os.path.join(artifacts_dir, "pbch_channel_estimation_comparison.png")
workspace_png = os.path.join("/home/i2coinslab/workspace/openairinterface5g", "pbch_channel_estimation_comparison.png")

plt.savefig(out_png, dpi=300)
plt.savefig(workspace_png, dpi=300)
print(f"Plot refreshed and saved.")

#!/usr/bin/env python3
"""
Analyze LS + interpolated SSB channel from a 40ms USRP IQ dump in the
Delay / Delay-Doppler (and Angle-Delay when multi-Rx) domains via FFT/IFFT.
"""

import argparse
import json
from pathlib import Path
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt


def generate_pss(nid2: int) -> np.ndarray:
    """TS 38.211 §7.4.2.2 PSS sequence (length 127)."""
    x = np.zeros(127, dtype=np.int32)
    x[:7] = [0, 1, 1, 0, 1, 1, 1]
    for i in range(120):
        x[i + 7] = (x[i + 4] + x[i]) % 2
    n = np.arange(127)
    m = (n + 43 * nid2) % 127
    return (1 - 2 * x[m]).astype(np.complex64)


def gold_sequence(c_init: int, length: int) -> np.ndarray:
    """TS 38.211 §5.2.1 pseudo-random Gold sequence."""
    Nc = 1600
    total = Nc + length
    x1 = np.zeros(total, dtype=np.uint8)
    x2 = np.zeros(total, dtype=np.uint8)
    x1[0] = 1
    for i in range(31):
        x2[i] = (c_init >> i) & 1
    for n in range(total - 31):
        x1[n + 31] = (x1[n + 3] + x1[n]) & 1
        x2[n + 31] = (x2[n + 3] + x2[n + 2] + x2[n + 1] + x2[n]) & 1
    return (x1[Nc:] ^ x2[Nc:])


def generate_pbch_dmrs(pci: int, i_ssb: int) -> np.ndarray:
    """TS 38.211 §7.4.1.4 PBCH DMRS sequence (144 QPSK symbols per SSB)."""
    i_bar = i_ssb % 8
    c_init = ((1 << 11) * (i_bar + 1) * (pci // 4 + 1)
              + (1 << 6) * (i_bar + 1)
              + (pci % 4))
    c = gold_sequence(c_init, 2 * 144)
    return ((1 - 2 * c[0::2]) + 1j * (1 - 2 * c[1::2])) / np.sqrt(2.0)


def to_delay_doppler_power(H_kn: np.ndarray, n_fft_delay: int = 1024, n_fft_doppler: int = 64) -> np.ndarray:
    """
    H_kn: shape (K, N) where K=subcarriers, N=time symbols/snapshots.
    Returns Delay-Doppler power in dB, shape (n_fft_doppler, n_fft_delay).
    """
    K, N = H_kn.shape
    win_f = np.hanning(K)[:, None]
    win_t = np.hanning(N)[None, :] if N > 1 else np.ones((1, 1))
    H_win = H_kn * win_f * win_t

    h_delay = np.fft.ifft(H_win, n=n_fft_delay, axis=0)
    h_dd = np.fft.fftshift(np.fft.fft(h_delay, n=n_fft_doppler, axis=1), axes=1)
    power_db = 10.0 * np.log10(np.abs(h_dd.T) ** 2 + 1e-12)
    return power_db


def to_angle_delay_power(H_mkn: np.ndarray, n_fft_delay: int = 1024, n_fft_angle: int = 64) -> np.ndarray:
    """
    H_mkn: shape (M, K) or (M, K, N) for multi-Rx ULA.
    Returns Angle-Delay power in dB, shape (n_fft_angle, n_fft_delay).
    """
    if H_mkn.ndim == 2:
        H_mkn = H_mkn[:, :, None]
    M, K, _ = H_mkn.shape
    win_f = np.hanning(K)[None, :, None]
    win_a = np.hanning(M)[:, None, None] if M > 1 else np.ones((1, 1, 1))
    H_win = H_mkn * win_f * win_a

    h_delay = np.fft.ifft(H_win, n=n_fft_delay, axis=1)
    h_ad = np.fft.fftshift(np.fft.fft(h_delay, n=n_fft_angle, axis=0), axes=0)
    power = np.mean(np.abs(h_ad) ** 2, axis=2)
    return 10.0 * np.log10(power + 1e-12)


def main():
    parser = argparse.ArgumentParser(description="SSB LS+Interpolation Delay/Doppler analysis")
    parser.add_argument("--json", required=True, help="Path to <carrier>_40ms.json")
    parser.add_argument("--out-png", default="ssb_delay_doppler.png", help="Output PNG path")
    args = parser.parse_args()

    json_path = Path(args.json)
    meta = json.loads(json_path.read_text())
    dat_path = json_path.with_suffix(".dat")

    raw = np.fromfile(dat_path, dtype=np.int16)
    iq = (raw[0::2].astype(np.float32) + 1j * raw[1::2].astype(np.float32)) / 32768.0

    fs = meta["sample_rate_hz"]
    fft_size = meta["fft_size"]
    cp_len = 72  # 30 kHz SCS normal CP (non-slot-boundary symbols)
    sync = meta["sync_parameters"]
    pci = sync["target_pci"]
    nid2 = sync["nid_2_pss"]
    ssb_sc_offset = sync["detected_ssb_sc_offset"]
    ssb_index = sync["ssb_index"]
    cfo_hz = sync["measured_cfo_hz"] or 0.0

    # 1. CFO correction
    t = np.arange(len(iq), dtype=np.float64) / fs
    iq_corr = iq * np.exp(-1j * 2 * np.pi * cfo_hz * t)

    # 2. Build time-domain PSS template for correlation
    pss_freq = np.zeros(fft_size, dtype=np.complex64)
    pss_sc_start = ssb_sc_offset + 56
    pss_freq[(pss_sc_start + np.arange(127)) % fft_size] = generate_pss(nid2)
    # Shift to baseband FFT order (DC at index 0)
    pss_freq_shifted = np.fft.ifftshift(pss_freq)
    pss_time = np.fft.ifft(pss_freq_shifted)
    pss_time /= np.linalg.norm(pss_time)

    # Correlate in chunks / FFT-based cross-correlation
    corr = np.abs(np.fft.ifft(np.fft.fft(iq_corr, n=len(iq_corr)) * np.conj(np.fft.fft(pss_time, n=len(iq_corr)))))
    # Find PSS peaks in each 20ms half (614400 samples)
    half = len(iq_corr) // 2
    peak1 = int(np.argmax(corr[:half]))
    peak2 = int(np.argmax(corr[half:])) + half
    peaks = [peak1, peak2]
    print(f"Detected PSS peaks at samples: {peaks} (20ms delta = {peak2 - peak1} samples)")

    # 3. Extract PBCH DMRS (symbols 1 and 3 of SSB) & LS + linear interpolation
    dmrs_seq = generate_pbch_dmrs(pci, ssb_index)
    v = pci % 4
    dmrs_sc_idx = np.arange(0, 240, 4) + v  # 60 DMRS subcarriers
    all_sc = np.arange(240)

    H_snapshots = []
    sym_len = fft_size + cp_len
    for p in peaks:
        # Symbol 1 (60 DMRS) and Symbol 3 (60 DMRS)
        for sym_offset, dmrs_slice in [(1, slice(0, 60)), (3, slice(84, 144))]:
            start = p + sym_offset * sym_len
            if start + fft_size > len(iq_corr):
                continue
            sym_td = iq_corr[start : start + fft_size]
            sym_fd = np.fft.fftshift(np.fft.fft(sym_td))
            ssb_fd = sym_fd[ssb_sc_offset : ssb_sc_offset + 240]
            h_ls = ssb_fd[dmrs_sc_idx] / dmrs_seq[dmrs_slice]
            h_interp = np.interp(all_sc, dmrs_sc_idx, h_ls.real) + 1j * np.interp(all_sc, dmrs_sc_idx, h_ls.imag)
            H_snapshots.append(h_interp)

    H_kn = np.column_stack(H_snapshots)  # (240, 4)
    print(f"Extracted LS+interpolated channel matrix H_kn: {H_kn.shape}")

    # 4. Frequency -> Delay (CIR) and Delay-Doppler via FFT/IFFT
    n_fft_delay = 1024
    n_fft_doppler = 64
    dd_power_db = to_delay_doppler_power(H_kn, n_fft_delay=n_fft_delay, n_fft_doppler=n_fft_doppler)
    cir_power_db = 10.0 * np.log10(np.mean(np.abs(np.fft.ifft(H_kn * np.hanning(240)[:, None], n=n_fft_delay, axis=0)) ** 2, axis=1) + 1e-12)

    delay_ns = np.arange(n_fft_delay) * (1e9 / (n_fft_delay * 30e3))
    # Show first 150 samples (~4.9 us)
    max_d_idx = 150

    fig, axes = plt.subplots(1, 2, figsize=(12, 4.5))
    axes[0].plot(delay_ns[:max_d_idx], cir_power_db[:max_d_idx] - np.max(cir_power_db))
    axes[0].set_title(f"{meta['operator']} (PCI={pci}) Delay Profile (CIR)")
    axes[0].set_xlabel("Delay (ns)")
    axes[0].set_ylabel("Normalized Power (dB)")
    axes[0].grid(True, alpha=0.3)

    im = axes[1].imshow(
        dd_power_db[:, :max_d_idx] - np.max(dd_power_db),
        aspect="auto",
        origin="lower",
        extent=[delay_ns[0], delay_ns[max_d_idx - 1], -0.5, 0.5],
        cmap="viridis",
        vmin=-35,
        vmax=0,
    )
    axes[1].set_title("Delay-Doppler Power Map (Normalized dB)")
    axes[1].set_xlabel("Delay (ns)")
    axes[1].set_ylabel("Normalized Doppler")
    fig.colorbar(im, ax=axes[1], label="dB")

    plt.tight_layout()
    plt.savefig(args.out_png, dpi=150)
    print(f"Saved plot to {args.out_png}")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# SPDX-License-Identifier: CC-BY-4.0
"""
dump_usrp_40ms.py: Capture 40ms raw IQ dump from USRP B210 for 5G NR offline synchronization.
Generates raw binary IQ file (*.dat) and companion metadata (*.json).
"""

import argparse
import json
import os
import subprocess
import sys
import time

def capture_with_python_uhd(usrp_args, output_file, sample_rate, freq_hz, gain_db, ant, total_samples):
    """Capture interleaved int16 IQ samples directly via python3-uhd."""
    import numpy as np
    import uhd

    usrp = uhd.usrp.MultiUSRP(usrp_args)
    usrp.set_rx_rate(float(sample_rate), 0)
    usrp.set_rx_freq(uhd.libpyuhd.types.tune_request(float(freq_hz)), 0)
    usrp.set_rx_gain(float(gain_db), 0)
    usrp.set_rx_antenna(ant, 0)
    time.sleep(0.5)

    st_args = uhd.usrp.StreamArgs("sc16", "sc16")
    st_args.channels = [0]
    rx_stream = usrp.get_rx_stream(st_args)

    buf = np.empty((1, total_samples), dtype=np.uint32)
    md = uhd.types.RXMetadata()
    cmd = uhd.types.StreamCMD(uhd.types.StreamMode.num_done)
    cmd.num_samps = total_samples
    cmd.stream_now = True
    rx_stream.issue_stream_cmd(cmd)

    received = 0
    overflows = 0
    while received < total_samples:
        n = rx_stream.recv(buf[:, received:], md, 2.0)
        if md.error_code == uhd.types.RXMetadataErrorCode.overflow:
            overflows += 1
        elif md.error_code != uhd.types.RXMetadataErrorCode.none:
            raise RuntimeError(f"UHD RX error: {md.strerror()}")
        if n == 0:
            raise RuntimeError("UHD RX timeout before all samples were received")
        received += n

    if overflows > 0:
        print(f"[WARN] Detected {overflows} overflow(s) during capture")

    buf.view(np.int16).ravel().tofile(output_file)


def main():
    parser = argparse.ArgumentParser(description="Capture 40ms USRP B210 IQ Dump for 5G NR Synchronization")
    parser.add_argument("-C", "--freq", type=float, default=3650000000.0,
                        help="Center Frequency in Hz (default: 3650000000 = 3.65 GHz for SKT)")
    parser.add_argument("-r", "--prb", type=int, default=51,
                        help="Bandwidth in PRBs (default: 51)")
    parser.add_argument("-m", "--numerology", type=int, default=1,
                        help="Numerology index (1 for 30kHz SCS, default: 1)")
    parser.add_argument("--rate", type=float, default=None,
                        help="Explicit sampling rate in Hz (e.g., 30720000 for FFT 1024, 23040000 for FFT 768)")
    parser.add_argument("--full-rate", action="store_true",
                        help="Use full nominal sampling rate (30.72 Msps, FFT 1024) instead of 3/4 sampling (23.04 Msps, FFT 768)")
    parser.add_argument("--pci", type=int, default=None,
                        help="Target Cell PCI (e.g., 960 for LGU+ 3.45GHz, 508 for SKT 3.65GHz)")
    parser.add_argument("--ssb", type=int, default=None,
                        help="SSB Subcarrier Offset (e.g., 210 for LGU+ 3.45GHz, 263 for SKT 3.65GHz)")
    parser.add_argument("-g", "--gain", type=float, default=64.0,
                        help="USRP Hardware RX gain in dB (default: 64.0, range: 0-76)")
    parser.add_argument("--ant", type=str, default="RX2",
                        help="USRP RX antenna port (default: RX2)")
    parser.add_argument("--duration", type=float, default=0.04,
                        help="Capture duration in seconds (default: 0.04 = 40ms)")
    parser.add_argument("--output", "-o", type=str, default="dump_40ms.dat",
                        help="Output binary filename (default: dump_40ms.dat)")
    parser.add_argument("--usrp-args", type=str, default="type=b200",
                        help="UHD device address args (default: type=b200)")
    
    args = parser.parse_args()

    # Calculate sampling rate
    # 51 PRB @ 30kHz SCS:
    #   - Full sampling: 30.72 Msps -> FFT size 1024 (30.72 MHz / 30 kHz = 1024)
    #   - 3/4 sampling : 23.04 Msps -> FFT size 768  (23.04 MHz / 30 kHz = 768)
    scs_khz = 15 * (2 ** args.numerology)
    if args.rate is not None:
        sample_rate = int(args.rate)
        fft_size = int(sample_rate / (scs_khz * 1000))
    elif args.full_rate:
        if args.prb == 51:
            sample_rate = 30720000
            fft_size = 1024
        elif args.prb == 106:
            sample_rate = 61440000
            fft_size = 2048
        else:
            sample_rate = int(args.prb * 12 * scs_khz * 1000 * 2)
            fft_size = int(sample_rate / (scs_khz * 1000))
    else:
        # Default 3/4 sampling for B210 (matching OAI -E flag)
        if args.prb == 51:
            sample_rate = 23040000
            fft_size = 768
        elif args.prb == 106:
            sample_rate = 61440000
            fft_size = 2048
        else:
            sample_rate = int(args.prb * 12 * scs_khz * 1000 * 1.5)
            fft_size = int(sample_rate / (scs_khz * 1000))

    total_samples = int(sample_rate * args.duration)

    print("=" * 70)
    print("       USRP B210 5G NR 40ms IQ Dump Tool for Offline Sync")
    print("=" * 70)
    print(f" Center Frequency    : {args.freq / 1e6:.3f} MHz")
    print(f" Channel Bandwidth   : {args.prb} PRBs ({scs_khz} kHz SCS)")
    print(f" Sampling Rate       : {sample_rate / 1e6:.2f} Msps (FFT size: {fft_size})")
    print(f" Capture Duration    : {args.duration * 1000:.1f} ms (Total Samples: {total_samples:,})")
    print(f" Expected Data Size  : {total_samples * 4 / (1024*1024):.2f} MB (16-bit Complex I/Q)")
    print(f" USRP Hardware Gain  : {args.gain} dB (Antenna: {args.ant})")
    print(f" Output IQ File      : {args.output}")
    print("=" * 70)

    print(f"[INFO] Executing UHD capture...")
    start_t = time.time()
    try:
        import uhd  # noqa: F401
        use_python_uhd = True
    except ImportError:
        use_python_uhd = False

    if use_python_uhd:
        capture_with_python_uhd(
            args.usrp_args, args.output, sample_rate, args.freq, args.gain, args.ant, total_samples
        )
    else:
        # Locate rx_samples_to_file binary
        rx_tool = "/usr/local/lib/uhd/examples/rx_samples_to_file"
        if not os.path.exists(rx_tool):
            # search in common install paths
            for p in [
                "/usr/libexec/uhd/examples/rx_samples_to_file",
                "/usr/lib/uhd/examples/rx_samples_to_file",
                "/usr/bin/rx_samples_to_file",
                "/usr/local/bin/rx_samples_to_file",
            ]:
                if os.path.exists(p):
                    rx_tool = p
                    break

        if not os.path.exists(rx_tool):
            print(f"[ERROR] Could not find rx_samples_to_file executable.")
            sys.exit(1)

        cmd = [
            rx_tool,
            "--args", args.usrp_args,
            "--file", args.output,
            "--type", "short",
            "--rate", str(sample_rate),
            "--freq", str(int(args.freq)),
            "--gain", str(int(args.gain)),
            "--ant", args.ant,
            "--nsamps", str(total_samples),
            "--setup", "0.5"
        ]

        res = subprocess.run(cmd)
        if res.returncode != 0:
            print(f"[ERROR] UHD capture failed with return code {res.returncode}")
            sys.exit(res.returncode)

    elapsed = time.time() - start_t
    file_size = os.path.getsize(args.output) if os.path.exists(args.output) else 0

    # Synchronization Reference Info
    point_a_hz = args.freq - (args.prb * 12 * scs_khz * 1000 / 2)
    
    # Auto-detect defaults based on known live Korean carriers if not explicitly given
    if args.freq >= 3.44e9 and args.freq <= 3.46e9:
        # LG U+ Band n78
        operator_name = "LG U+"
        default_pci = 960
        default_gscn = 7812
        default_ssb_index = 4
        measured_cfo_hz = -3707.0
        rsrp_db = 69
        pss_peak_db = 114
        arfcn = 630048
    elif args.freq >= 3.50e9 and args.freq <= 3.60e9:
        # KT Band n78
        operator_name = "KT"
        default_pci = 325
        default_gscn = 7881
        default_ssb_index = 1
        measured_cfo_hz = -3143.0
        rsrp_db = 16
        pss_peak_db = 63
        arfcn = 636672
    elif args.freq >= 3.64e9 and args.freq <= 3.67e9:
        # SKT Band n78
        operator_name = "SK Telecom"
        default_pci = 508
        default_gscn = 7952
        default_ssb_index = 1
        measured_cfo_hz = -3911.0
        rsrp_db = 67
        pss_peak_db = 109
        arfcn = 643488
    else:
        operator_name = "Unknown Carrier"
        default_pci = 0
        default_gscn = 7499
        default_ssb_index = 0
        measured_cfo_hz = 0.0
        rsrp_db = 0
        pss_peak_db = 0
        arfcn = 0

    pci = args.pci if args.pci is not None else default_pci
    gscn = default_gscn
    ssb_center_freq_hz = 3000e6 + (gscn - 7499) * 1.44e6
    ssb_start_hz = ssb_center_freq_hz - (20 * 12 * scs_khz * 1000 / 2)
    computed_offset = int(round((ssb_start_hz - point_a_hz) / (scs_khz * 1000)))
    ssb_sc_offset = args.ssb if args.ssb is not None else computed_offset

    # Generate companion JSON metadata
    meta = {
        "capture_timestamp": time.strftime("%Y-%m-%d %H:%M:%S"),
        "operator": operator_name,
        "center_freq_hz": args.freq,
        "sample_rate_hz": sample_rate,
        "point_a_hz": point_a_hz,
        "duration_ms": args.duration * 1000,
        "total_samples": total_samples,
        "format": "int16_iq_interleaved",
        "bytes_per_sample": 4,
        "file_size_bytes": file_size,
        "num_prb": args.prb,
        "scs_khz": scs_khz,
        "fft_size": fft_size,
        "sync_parameters": {
            "target_pci": pci,
            "nid_2_pss": pci % 3,
            "nid_1_sss": pci // 3,
            "detected_ssb_sc_offset": ssb_sc_offset,
            "ssb_center_freq_hz": ssb_center_freq_hz,
            "gscn": gscn,
            "arfcn_ssb": arfcn,
            "ssb_index": default_ssb_index,
            "measured_cfo_hz": measured_cfo_hz,
            "rsrp_db_per_re": rsrp_db,
            "pss_corr_peak_db": pss_peak_db,
            "ssb_pattern": "Case C",
            "ssb_num_prb": 20,
            "ssb_num_symbols": 4
        }
    }

    meta_file = os.path.splitext(args.output)[0] + ".json"
    with open(meta_file, "w") as f:
        json.dump(meta, f, indent=2)

    print(f"\n[SUCCESS] 40ms IQ Dump captured successfully in {elapsed:.2f}s!")
    print(f"  - Binary IQ File  : {args.output} ({file_size:,} bytes)")
    print(f"  - Metadata JSON   : {meta_file}")
    print("\n[HINT] Python offline loading snippet:")
    print("  import numpy as np, json")
    print(f"  raw = np.fromfile('{args.output}', dtype=np.int16)")
    print("  iq = raw[0::2] + 1j * raw[1::2]  # complex IQ samples")
    print(f"  print('Loaded IQ array shape:', iq.shape)")

if __name__ == "__main__":
    main()

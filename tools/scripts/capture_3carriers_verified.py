#!/usr/bin/env python3
# SPDX-License-Identifier: CC-BY-4.0
"""
capture_3carriers_verified.py:
Field-ready 5G NR Band n78 (LGU+, KT, SKT) verified 40ms IQ dump pipeline.

Per carrier:
  1. Fast-path check on known center frequency with nr-uesoftmodem (--ue-scan-carrier).
  2. If sync fails, fallback sweep across the carrier's 100 MHz n78 allocation
     (10 MHz step, 18.36 MHz Rx BW -> 8.36 MHz overlap, no blind spots), stopping
     immediately once Initial Sync / PBCH decode is verified.
  3. Capture 40 ms @ 30.72 Msps (51 PRB, FFT 1024, 30 kHz SCS) IQ dump via USRP B210
     with optional auto-gain probe (clipping/headroom check) and overflow retry.
  4. Save <carrier>_40ms.dat and <carrier>_40ms.json populated with live measured
     sync parameters (PCI, GSCN, SSB SC offset, SSB index, RSRP, CFO).
"""

import argparse
import json
import math
import os
import re
import signal
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path


SAMPLE_RATE_HZ = 30720000
NUM_PRB = 51
NUMEROLOGY = 1
SCS_KHZ = 30
FFT_SIZE = 1024
DURATION_S = 0.04
TOTAL_SAMPLES = int(SAMPLE_RATE_HZ * DURATION_S)  # 1,228,800

# Korean 3-carrier Band n78 definitions (10 MHz step fallback sweep covers full allocation)
CARRIER_CONFIGS = {
    "lgu": {
        "operator": "LG U+",
        "fast_freq_hz": 3450000000,
        "sweep_start_hz": 3405000000,
        "sweep_end_hz": 3515000000,
        "sweep_step_hz": 10000000,
    },
    "kt": {
        "operator": "KT",
        "fast_freq_hz": 3547500000,
        "sweep_start_hz": 3505000000,
        "sweep_end_hz": 3595000000,
        "sweep_step_hz": 10000000,
    },
    "skt": {
        "operator": "SK Telecom",
        "fast_freq_hz": 3655200000,
        "sweep_start_hz": 3605000000,
        "sweep_end_hz": 3695000000,
        "sweep_step_hz": 10000000,
    },
}

# OAI nr-uesoftmodem log patterns
RE_SCAN_GSCN = re.compile(
    r"Scanning GSCN:\s*(\d+),\s*with SSB offset:\s*(\d+),\s*SSB Freq:\s*([\d\.]+)",
    re.IGNORECASE,
)
RE_PSS_PEAK = re.compile(
    r"nr_synchro_time:\s*Sync source \(nid2\) = (\d+), Peak found at pos \d+, "
    r"val = (\d+) dB power over signal avg (\d+) dB, ffo (-?\d+)",
    re.IGNORECASE,
)
RE_CELL_DET = re.compile(
    r"Cell Detected with GSCN:\s*(\d+),\s*SSB SC offset:\s*(\d+),\s*SSB Ref:\s*([\d\.]+),\s*"
    r"PSS Corr peak:\s*(\d+) dB,\s*PSS Corr Average:\s*(\d+)",
    re.IGNORECASE,
)
RE_PBCH_OK = re.compile(
    r"Initial sync: pbch decoded suce?ssfully,\s*ssb index\s*(\d+)",
    re.IGNORECASE,
)
RE_PBCH_FAIL = re.compile(r"Initial sync: pbch not decoded", re.IGNORECASE)
RE_PCI = re.compile(r"Initial sync successful,\s*PCI:\s*(\d+)", re.IGNORECASE)
RE_RSRP = re.compile(r"pbch rx ok\.\s*rsrp:\s*(-?\d+)\s*dB/RE", re.IGNORECASE)
RE_CFO = re.compile(r"Measured Carrier Frequency offset\s*(-?\d+)\s*Hz", re.IGNORECASE)
RE_SYNCED = re.compile(r"(UE synchronized!|Got synch:|\bIn synch\b)", re.IGNORECASE)
RE_BARRED = re.compile(r"Cell is barred", re.IGNORECASE)
RE_USRP_ERR = re.compile(
    r"(No UHD Devices Found|Failed to open USRP|cannot find any USRP|LookupError: KeyError: No devices found)",
    re.IGNORECASE,
)
RE_ANSI = re.compile(r"\x1b\[[0-9;]*[a-zA-Z]")


def check_usrp_connected(usrp_args):
    """Verify USRP hardware is connected before starting scan/capture."""
    try:
        import uhd

        devices = uhd.find(usrp_args)
        if not devices:
            return False, []
        return True, [d.to_string() for d in devices]
    except ImportError:
        pass
    except Exception as exc:
        return False, [f"uhd.find error: {exc}"]

    try:
        res = subprocess.run(
            ["uhd_find_devices", "--args", usrp_args],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=5,
        )
        if res.returncode == 0 and "Device Address:" in res.stdout:
            return True, [res.stdout.strip()]
        return False, []
    except Exception as exc:
        return False, [f"uhd_find_devices error: {exc}"]


def gscn_to_ssb_freq_hz(gscn):
    """3GPP TS 38.104 §5.4.3.1: 3000 MHz - 24250 MHz GSCN to SS_ref."""
    return 3000e6 + (gscn - 7499) * 1.44e6


def freq_hz_to_nr_arfcn(freq_hz):
    """3GPP TS 38.104 §5.4.2.1: 3000 MHz - 24250 MHz (delta_F_global = 15 kHz)."""
    return int(round(600000 + (freq_hz - 3000e6) / 15e3))


def find_modem_bin(repo_root, explicit_path=None):
    if explicit_path:
        if os.path.isfile(explicit_path) and os.access(explicit_path, os.X_OK):
            return explicit_path
        raise FileNotFoundError(f"nr-uesoftmodem not executable at: {explicit_path}")

    candidates = [
        repo_root / "cmake_targets" / "ran_build" / "build" / "nr-uesoftmodem",
        repo_root / "build" / "nr-uesoftmodem",
    ]
    for path in candidates:
        if path.is_file() and os.access(path, os.X_OK):
            return str(path)
    return str(candidates[0])


def build_candidate_freqs(cfg, fast_only=False):
    freqs = [int(cfg["fast_freq_hz"])]
    if fast_only:
        return freqs

    f = int(cfg["sweep_start_hz"])
    while f <= int(cfg["sweep_end_hz"]):
        if abs(f - freqs[0]) >= 2000000:
            freqs.append(f)
        f += int(cfg["sweep_step_hz"])
    return freqs


def terminate_process(proc, use_sudo=False):
    if proc is None or proc.poll() is not None:
        return
    try:
        if use_sudo and os.geteuid() != 0:
            subprocess.run(
                ["sudo", "kill", "-INT", str(proc.pid)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=2,
            )
        else:
            os.killpg(os.getpgid(proc.pid), signal.SIGINT)
        proc.wait(timeout=3)
    except Exception:
        try:
            if use_sudo and os.geteuid() != 0:
                subprocess.run(
                    ["sudo", "kill", "-KILL", str(proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    timeout=2,
                )
            else:
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
            proc.wait(timeout=2)
        except Exception:
            pass


def scan_frequency_with_modem(
    modem_bin,
    repo_root,
    freq_hz,
    dwell_s,
    modem_rxgain,
    usrp_args,
    log_file,
    use_sudo=False,
    extra_args="",
    dry_run=False,
):
    """Run nr-uesoftmodem --ue-scan-carrier at freq_hz and parse sync logs."""
    cmd = [
        modem_bin,
        "-C", str(int(freq_hz)),
        "-r", str(NUM_PRB),
        "--numerology", str(NUMEROLOGY),
        "--band", "78",
        "--ue-nb-ant-rx", "1",
        "--ue-nb-ant-tx", "1",
        "--ue-rxgain", str(int(modem_rxgain)),
        "--ue-fo-compensation",
        "--ue-scan-carrier",
        "--non-stop",
        "--usrp-args", usrp_args,
    ]

    default_conf = repo_root / "ci-scripts" / "conf_files" / "nrue.uicc.yaml"
    if default_conf.is_file():
        cmd.extend(["-O", str(default_conf)])

    if extra_args:
        cmd.extend(extra_args.split())

    if use_sudo and os.geteuid() != 0:
        cmd = ["sudo", "-E", "env", f"PATH={os.environ.get('PATH', '')}"] + cmd

    if dry_run:
        print(f"    [DRY-RUN] {' '.join(cmd)}")
        gscn = int(round((freq_hz - 3000e6) / 1.44e6)) + 7499
        ssb_center = gscn_to_ssb_freq_hz(gscn)
        point_a = freq_hz - (NUM_PRB * 12 * SCS_KHZ * 1000 / 2)
        ssb_start = ssb_center - (20 * 12 * SCS_KHZ * 1000 / 2)
        offset = int(round((ssb_start - point_a) / (SCS_KHZ * 1000)))
        return {
            "verified": True,
            "status": "DRY_RUN_SYNC",
            "freq_hz": int(freq_hz),
            "gscn": gscn,
            "ssb_offset": offset,
            "ssb_index": 0,
            "pci": 100,
            "pss_peak_db": 95,
            "pss_avg_db": 65,
            "rsrp_db": 55,
            "cfo_hz": -3200,
            "pbch_ok_count": 1,
            "pbch_fail_count": 0,
            "is_synced": True,
            "is_barred": False,
            "duration_s": 0.1,
            "log_file": str(log_file),
        }

    detected_gscn = None
    ssb_offset = None
    ssb_index = None
    detected_pci = None
    max_pss_peak = None
    max_pss_avg = None
    best_rsrp = None
    measured_cfo = None
    pbch_ok_count = 0
    pbch_fail_count = 0
    is_synced = False
    is_barred = False
    usrp_error = False
    sync_time = None

    env = os.environ.copy()
    build_dir = str(Path(modem_bin).parent)
    existing_ld = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = f"{build_dir}:{existing_ld}" if existing_ld else build_dir

    start_time = time.time()
    proc = None
    with open(log_file, "w", encoding="utf-8") as lf:
        lf.write(f"# Freq: {freq_hz / 1e6:.3f} MHz\n")
        lf.write(f"# Cmd : {' '.join(cmd)}\n")
        lf.write(f"# Time: {datetime.now().isoformat()}\n\n")
        try:
            proc = subprocess.Popen(
                cmd,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
                cwd=build_dir,
                env=env,
                start_new_session=True,
            )

            while True:
                if (time.time() - start_time) >= dwell_s:
                    break

                line = proc.stdout.readline()
                if not line and proc.poll() is not None:
                    break
                if not line:
                    time.sleep(0.02)
                    continue

                lf.write(line)
                lf.flush()
                clean = RE_ANSI.sub("", line.strip())

                m_pss = RE_PSS_PEAK.search(clean)
                if m_pss:
                    peak_val = int(m_pss.group(2))
                    avg_val = int(m_pss.group(3))
                    if max_pss_peak is None or peak_val > max_pss_peak:
                        max_pss_peak = peak_val
                        max_pss_avg = avg_val

                m_det = RE_CELL_DET.search(clean)
                if m_det:
                    detected_gscn = int(m_det.group(1))
                    ssb_offset = int(m_det.group(2))
                    if max_pss_peak is None:
                        max_pss_peak = int(m_det.group(4))
                        max_pss_avg = int(m_det.group(5))

                m_pbch = RE_PBCH_OK.search(clean)
                if m_pbch:
                    pbch_ok_count += 1
                    ssb_index = int(m_pbch.group(1))
                elif RE_PBCH_FAIL.search(clean):
                    pbch_fail_count += 1

                m_pci = RE_PCI.search(clean)
                if m_pci:
                    detected_pci = int(m_pci.group(1))

                m_rsrp = RE_RSRP.search(clean)
                if m_rsrp:
                    best_rsrp = int(m_rsrp.group(1))

                m_cfo = RE_CFO.search(clean)
                if m_cfo:
                    measured_cfo = int(m_cfo.group(1))

                if RE_SYNCED.search(clean):
                    is_synced = True
                    if sync_time is None:
                        sync_time = time.time()

                if RE_BARRED.search(clean):
                    is_barred = True

                if RE_USRP_ERR.search(clean):
                    usrp_error = True
                    break

                # Stop early as soon as PBCH + PCI + GSCN are all captured
                if (is_synced or pbch_ok_count > 0) and detected_pci is not None:
                    if detected_gscn is not None and (best_rsrp is not None or (time.time() - (sync_time or start_time)) >= 1.5):
                        break
                elif sync_time is not None and (time.time() - sync_time) >= 2.5:
                    break
        finally:
            terminate_process(proc, use_sudo=use_sudo)

    duration = round(time.time() - start_time, 2)
    verified = (is_synced or pbch_ok_count > 0) and (detected_pci is not None)
    if usrp_error:
        status = "USRP_ERROR"
    elif verified:
        status = "SYNC_LOCKED" if is_synced else "PBCH_DECODED"
    elif max_pss_peak is not None and (max_pss_peak - (max_pss_avg or 0) >= 20):
        status = "PSS_ONLY"
    else:
        status = "NO_SIGNAL"

    return {
        "verified": verified,
        "usrp_error": usrp_error,
        "status": status,
        "freq_hz": int(freq_hz),
        "gscn": detected_gscn,
        "ssb_offset": ssb_offset,
        "ssb_index": ssb_index,
        "pci": detected_pci,
        "pss_peak_db": max_pss_peak,
        "pss_avg_db": max_pss_avg,
        "rsrp_db": best_rsrp,
        "cfo_hz": measured_cfo,
        "pbch_ok_count": pbch_ok_count,
        "pbch_fail_count": pbch_fail_count,
        "is_synced": is_synced,
        "is_barred": is_barred,
        "duration_s": duration,
        "log_file": str(log_file),
    }


def _recv_samples_uhd(usrp, rx_stream, num_samples):
    import numpy as np
    import uhd

    buf = np.empty((1, num_samples), dtype=np.uint32)
    md = uhd.types.RXMetadata()
    cmd = uhd.types.StreamCMD(uhd.types.StreamMode.num_done)
    cmd.num_samps = num_samples
    cmd.stream_now = True
    rx_stream.issue_stream_cmd(cmd)

    received = 0
    overflows = 0
    while received < num_samples:
        n = rx_stream.recv(buf[:, received:], md, 2.0)
        if md.error_code == uhd.types.RXMetadataErrorCode.overflow:
            overflows += 1
        elif md.error_code != uhd.types.RXMetadataErrorCode.none:
            raise RuntimeError(f"UHD RX error: {md.strerror()}")
        if n == 0:
            raise RuntimeError("UHD RX timeout before all samples were received")
        received += n

    iq_int16 = buf.view(np.int16).ravel()
    return iq_int16, overflows


def _analyze_iq_stats(iq_int16):
    import numpy as np

    abs_vals = np.abs(iq_int16.astype(np.int32))
    peak = int(abs_vals.max()) if abs_vals.size else 0
    clip_count = int(np.count_nonzero(abs_vals >= 32700))
    clip_ratio = clip_count / float(abs_vals.size) if abs_vals.size else 0.0
    rms = float(np.sqrt(np.mean(iq_int16.astype(np.float64) ** 2))) if abs_vals.size else 0.0
    rms_dbfs = round(20.0 * math.log10(max(rms, 1e-6) / 32767.0), 2)
    return {
        "peak_int16": peak,
        "rms_int16": round(rms, 2),
        "rms_dbfs": rms_dbfs,
        "clipping_ratio": round(clip_ratio, 6),
    }


def capture_iq_40ms(
    usrp_args,
    output_file,
    freq_hz,
    ant,
    dump_gain,
    max_retries=2,
    dry_run=False,
):
    """Capture 40 ms @ 30.72 Msps with optional auto-gain probe and overflow retry."""
    if dry_run:
        gain_used = 50.0 if dump_gain == "auto" else float(dump_gain)
        print(f"    [DRY-RUN] Capture 40ms IQ -> {output_file} @ {freq_hz/1e6:.3f} MHz (gain={gain_used} dB)")
        return {
            "rx_gain_db": gain_used,
            "antenna": ant,
            "peak_int16": 12000,
            "rms_int16": 2100.0,
            "rms_dbfs": -23.86,
            "clipping_ratio": 0.0,
            "overflows": 0,
            "file_size_bytes": TOTAL_SAMPLES * 4,
        }

    import uhd

    usrp = uhd.usrp.MultiUSRP(usrp_args)
    usrp.set_rx_rate(float(SAMPLE_RATE_HZ), 0)
    usrp.set_rx_freq(uhd.libpyuhd.types.tune_request(float(freq_hz)), 0)
    usrp.set_rx_antenna(ant, 0)

    st_args = uhd.usrp.StreamArgs("sc16", "sc16")
    st_args.channels = [0]
    rx_stream = usrp.get_rx_stream(st_args)

    # Auto-gain probe (2 ms bursts) to prevent ADC clipping or underflow outdoors
    if str(dump_gain).lower() == "auto":
        gain_db = 50.0
        probe_samples = int(SAMPLE_RATE_HZ * 0.002)  # 2 ms
        for step in range(4):
            usrp.set_rx_gain(gain_db, 0)
            time.sleep(0.25 if step > 0 else 0.5)
            probe_iq, _ = _recv_samples_uhd(usrp, rx_stream, probe_samples)
            st = _analyze_iq_stats(probe_iq)
            peak = st["peak_int16"]
            clip = st["clipping_ratio"]
            print(
                f"    [AGC {step+1}/4] gain={gain_db:.1f} dB -> "
                f"peak={peak}/32767, rms={st['rms_dbfs']} dBFS, clip={clip*100:.3f}%"
            )
            if clip > 0.001 or peak >= 30000:
                new_gain = max(10.0, gain_db - 12.0)
            elif peak > 24000:
                new_gain = max(10.0, gain_db - 6.0)
            elif peak < 2500:
                new_gain = min(74.0, gain_db + 10.0)
            elif peak < 5000:
                new_gain = min(74.0, gain_db + 5.0)
            else:
                break
            if new_gain == gain_db:
                break
            gain_db = new_gain
    else:
        gain_db = float(dump_gain)
        usrp.set_rx_gain(gain_db, 0)
        time.sleep(0.5)

    # Final 40 ms capture with overflow retry
    iq_int16 = None
    overflows = 0
    for attempt in range(1, max_retries + 2):
        iq_int16, overflows = _recv_samples_uhd(usrp, rx_stream, TOTAL_SAMPLES)
        if overflows == 0:
            break
        print(f"    [WARN] Attempt {attempt}: {overflows} UHD overflow(s), retrying...")
        time.sleep(0.2)

    iq_int16.tofile(output_file)
    stats = _analyze_iq_stats(iq_int16)
    file_size = os.path.getsize(output_file)

    return {
        "rx_gain_db": round(gain_db, 1),
        "antenna": ant,
        "peak_int16": stats["peak_int16"],
        "rms_int16": stats["rms_int16"],
        "rms_dbfs": stats["rms_dbfs"],
        "clipping_ratio": stats["clipping_ratio"],
        "overflows": overflows,
        "file_size_bytes": file_size,
    }


def write_carrier_metadata(meta_file, operator, center_freq_hz, sync_res, cap_stats, tag="sync_ok", fallback_dump=False):
    point_a_hz = center_freq_hz - (NUM_PRB * 12 * SCS_KHZ * 1000 / 2)
    gscn = sync_res["gscn"]
    ssb_center_freq_hz = gscn_to_ssb_freq_hz(gscn) if gscn is not None else None
    arfcn = freq_hz_to_nr_arfcn(ssb_center_freq_hz) if ssb_center_freq_hz is not None else None

    ssb_sc_offset = sync_res["ssb_offset"]
    if ssb_sc_offset is None and ssb_center_freq_hz is not None:
        ssb_start_hz = ssb_center_freq_hz - (20 * 12 * SCS_KHZ * 1000 / 2)
        ssb_sc_offset = int(round((ssb_start_hz - point_a_hz) / (SCS_KHZ * 1000)))

    pci = sync_res["pci"]
    meta = {
        "capture_timestamp": time.strftime("%Y-%m-%d %H:%M:%S"),
        "tag": tag,
        "operator": operator,
        "center_freq_hz": float(center_freq_hz),
        "sample_rate_hz": SAMPLE_RATE_HZ,
        "point_a_hz": float(point_a_hz),
        "duration_ms": DURATION_S * 1000.0,
        "total_samples": TOTAL_SAMPLES,
        "format": "int16_iq_interleaved",
        "bytes_per_sample": 4,
        "file_size_bytes": cap_stats["file_size_bytes"],
        "num_prb": NUM_PRB,
        "scs_khz": SCS_KHZ,
        "fft_size": FFT_SIZE,
        "sync_parameters": {
            "target_pci": pci,
            "nid_2_pss": (pci % 3) if pci is not None else None,
            "nid_1_sss": (pci // 3) if pci is not None else None,
            "detected_ssb_sc_offset": ssb_sc_offset,
            "ssb_center_freq_hz": ssb_center_freq_hz,
            "gscn": gscn,
            "arfcn_ssb": arfcn,
            "ssb_index": sync_res["ssb_index"],
            "measured_cfo_hz": float(sync_res["cfo_hz"]) if sync_res["cfo_hz"] is not None else None,
            "rsrp_db_per_re": sync_res["rsrp_db"],
            "pss_corr_peak_db": sync_res["pss_peak_db"],
            "ssb_pattern": "Case C",
            "ssb_num_prb": 20,
            "ssb_num_symbols": 4,
        },
        "capture_quality": {
            "rx_gain_db": cap_stats["rx_gain_db"],
            "antenna": cap_stats["antenna"],
            "peak_int16": cap_stats["peak_int16"],
            "rms_int16": cap_stats["rms_int16"],
            "rms_dbfs": cap_stats["rms_dbfs"],
            "clipping_ratio": cap_stats["clipping_ratio"],
            "overflows": cap_stats["overflows"],
        },
        "verification": {
            "verified_by_modem": sync_res["verified"],
            "status": sync_res["status"],
            "fallback_to_fast_path": fallback_dump,
            "pbch_ok_count": sync_res["pbch_ok_count"],
            "is_barred": sync_res["is_barred"],
            "modem_log": sync_res["log_file"],
        },
    }

    with open(meta_file, "w", encoding="utf-8") as f:
        json.dump(meta, f, indent=2)


def main():
    parser = argparse.ArgumentParser(
        description="Verified 3-Carrier (LGU+, KT, SKT) 5G NR 40ms IQ Dump Pipeline"
    )
    parser.add_argument(
        "--carriers",
        type=str,
        default="lgu,kt,skt",
        help="Comma-separated carriers to capture (default: lgu,kt,skt)",
    )
    parser.add_argument(
        "-o", "--output-dir",
        type=str,
        default=None,
        help="Output directory (default: ./dumps_3carriers_<timestamp>)",
    )
    parser.add_argument(
        "--modem-bin",
        type=str,
        default=None,
        help="Explicit path to nr-uesoftmodem binary",
    )
    parser.add_argument(
        "--modem-rxgain",
        type=float,
        default=105.0,
        help="OAI nr-uesoftmodem --ue-rxgain value for scanning (default: 105)",
    )
    parser.add_argument(
        "--dump-gain",
        type=str,
        default="auto",
        help="USRP hardware RX gain in dB for IQ dump, or 'auto' for AGC probe (default: auto)",
    )
    parser.add_argument(
        "--ant",
        type=str,
        default="RX2",
        help="USRP RX antenna port for IQ dump (default: RX2)",
    )
    parser.add_argument(
        "--usrp-args",
        type=str,
        default="type=b200",
        help="UHD device args (default: type=b200)",
    )
    parser.add_argument(
        "--dwell-time",
        type=float,
        default=10.0,
        help="Max scan dwell time per candidate frequency in seconds (default: 10.0)",
    )
    parser.add_argument(
        "--fast-only",
        action="store_true",
        help="Only check known default frequencies without fallback band sweep",
    )
    parser.add_argument(
        "--use-sudo",
        action="store_true",
        help="Run nr-uesoftmodem with sudo when not already root",
    )
    parser.add_argument(
        "--extra-modem-args",
        type=str,
        default="",
        help="Extra CLI arguments forwarded to nr-uesoftmodem",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Simulate pipeline without accessing USRP hardware",
    )

    args = parser.parse_args()

    script_dir = Path(__file__).resolve().parent
    repo_root = script_dir.parent.parent
    modem_bin = find_modem_bin(repo_root, args.modem_bin)

    if not args.dry_run and not os.path.isfile(modem_bin):
        print(f"[ERROR] nr-uesoftmodem not found at: {modem_bin}", file=sys.stderr)
        sys.exit(1)

    selected = [c.strip().lower() for c in args.carriers.split(",") if c.strip()]
    for c in selected:
        if c not in CARRIER_CONFIGS:
            print(f"[ERROR] Unknown carrier '{c}'. Valid: {', '.join(CARRIER_CONFIGS.keys())}", file=sys.stderr)
            sys.exit(1)

    detected_devices = []
    if not args.dry_run:
        ok_usrp, detected_devices = check_usrp_connected(args.usrp_args)
        if not ok_usrp:
            print(f"[ERROR] No USRP device detected (args='{args.usrp_args}').", file=sys.stderr)
            print("        Check USB 3.0 cable / power / permissions, or verify with: uhd_find_devices", file=sys.stderr)
            if detected_devices:
                print(f"        Details: {detected_devices[0]}", file=sys.stderr)
            sys.exit(1)

    ts = datetime.now().strftime("%Y%m%d_%H%M%S")
    out_dir = Path(args.output_dir) if args.output_dir else Path(f"./dumps_3carriers_{ts}")
    log_dir = out_dir / "logs"
    log_dir.mkdir(parents=True, exist_ok=True)

    print("=" * 84)
    print("  5G NR Band n78 Verified 3-Carrier 40ms IQ Dump Pipeline (30.72 Msps / 51 PRB)")
    print("=" * 84)
    print(f"  Carriers       : {', '.join(c.upper() for c in selected)}")
    print(f"  Modem Binary   : {modem_bin}")
    if detected_devices:
        print(f"  USRP Device    : {detected_devices[0]}")
    print(f"  Modem RX Gain  : {args.modem_rxgain} dB | Dump Gain: {args.dump_gain} | Ant: {args.ant}")
    print(f"  Dwell / Mode   : {args.dwell_time}s | {'Fast-path only' if args.fast_only else 'Fast-path + 10 MHz Fallback Sweep'}")
    print(f"  Output Dir     : {out_dir.resolve()}")
    print("=" * 84)

    summary = []
    for carrier in selected:
        cfg = CARRIER_CONFIGS[carrier]
        candidates = build_candidate_freqs(cfg, fast_only=args.fast_only)
        print(f"\n>>> [{carrier.upper()} - {cfg['operator']}] Starting SSB verification ({len(candidates)} candidate(s))")

        verified_res = None
        fast_path_res = None
        for idx, freq_hz in enumerate(candidates):
            phase = "FAST-PATH" if idx == 0 else f"SWEEP {idx}/{len(candidates)-1}"
            log_file = log_dir / f"{carrier}_{idx+1:02d}_{freq_hz/1e6:.3f}MHz.log"
            print(f"  [{phase}] Scanning {freq_hz/1e6:.3f} MHz (max {args.dwell_time:.0f}s)...")

            res = scan_frequency_with_modem(
                modem_bin=modem_bin,
                repo_root=repo_root,
                freq_hz=freq_hz,
                dwell_s=args.dwell_time,
                modem_rxgain=args.modem_rxgain,
                usrp_args=args.usrp_args,
                log_file=log_file,
                use_sudo=args.use_sudo,
                extra_args=args.extra_modem_args,
                dry_run=args.dry_run,
            )

            if idx == 0:
                fast_path_res = res

            print(
                f"    -> [{res['status']}] PCI={res['pci']} | GSCN={res['gscn']} | "
                f"SSB_off={res['ssb_offset']} | RSRP={res['rsrp_db']} dB/RE | "
                f"PBCH_OK={res['pbch_ok_count']} ({res['duration_s']}s)"
            )

            if res.get("usrp_error"):
                print(f"[ERROR] USRP disconnected or failed to open during scan (see {log_file}). Aborting.", file=sys.stderr)
                sys.exit(1)

            if res["verified"]:
                verified_res = res
                break

            if not args.dry_run and idx < len(candidates) - 1:
                time.sleep(0.5)

        # Allow UHD device to settle after nr-uesoftmodem exits
        if not args.dry_run:
            time.sleep(1.0)

        if verified_res is not None:
            sync_ok = True
            tag = "sync_ok"
            meta_sync_res = verified_res
            dump_freq_hz = verified_res["freq_hz"]
            dat_file = out_dir / f"{carrier}_40ms.dat"
            json_file = out_dir / f"{carrier}_40ms.json"
            print(
                f"  [DUMP] Capturing 40ms IQ for {carrier.upper()} @ {dump_freq_hz/1e6:.3f} MHz "
                f"(PCI={verified_res['pci']}, GSCN={verified_res['gscn']})..."
            )
        else:
            sync_ok = False
            tag = "sync_fail"
            meta_sync_res = fast_path_res
            dump_freq_hz = int(cfg["fast_freq_hz"])
            dat_file = out_dir / f"{carrier}_40ms_sync_fail.dat"
            json_file = out_dir / f"{carrier}_40ms_sync_fail.json"
            print(
                f"  [FALLBACK-DUMP] {carrier.upper()}: Sync failed across all candidates. "
                f"Capturing 40ms IQ on fast-path freq @ {dump_freq_hz/1e6:.3f} MHz (tag={tag})..."
            )

        cap_stats = capture_iq_40ms(
            usrp_args=args.usrp_args,
            output_file=str(dat_file),
            freq_hz=dump_freq_hz,
            ant=args.ant,
            dump_gain=args.dump_gain,
            dry_run=args.dry_run,
        )

        write_carrier_metadata(
            meta_file=json_file,
            operator=cfg["operator"],
            center_freq_hz=dump_freq_hz,
            sync_res=meta_sync_res,
            cap_stats=cap_stats,
            tag=tag,
            fallback_dump=(not sync_ok),
        )

        clip_warn = " [CLIP WARN]" if cap_stats["clipping_ratio"] > 0.001 else ""
        ovf_warn = " [OVERFLOW WARN]" if cap_stats["overflows"] > 0 else ""
        status_label = "OK" if sync_ok else "SYNC_FAIL"
        print(
            f"  [{status_label}] Saved {dat_file.name} + {json_file.name} | "
            f"gain={cap_stats['rx_gain_db']} dB, peak={cap_stats['peak_int16']}/32767, "
            f"rms={cap_stats['rms_dbfs']} dBFS, ovf={cap_stats['overflows']}{clip_warn}{ovf_warn}"
        )

        summary.append({
            "carrier": carrier,
            "operator": cfg["operator"],
            "ok": sync_ok,
            "tag": tag,
            "center_freq_mhz": round(dump_freq_hz / 1e6, 3),
            "pci": meta_sync_res["pci"],
            "gscn": meta_sync_res["gscn"],
            "ssb_offset": meta_sync_res["ssb_offset"],
            "rsrp_db": meta_sync_res["rsrp_db"],
            "cfo_hz": meta_sync_res["cfo_hz"],
            "dump_gain_db": cap_stats["rx_gain_db"],
            "peak_int16": cap_stats["peak_int16"],
            "clipping_ratio": cap_stats["clipping_ratio"],
            "overflows": cap_stats["overflows"],
            "dat_file": str(dat_file),
            "json_file": str(json_file),
        })

    # Write overall summary
    summary_file = out_dir / "summary.json"
    with open(summary_file, "w", encoding="utf-8") as f:
        json.dump(
            {"timestamp": ts, "sample_rate_hz": SAMPLE_RATE_HZ, "duration_ms": DURATION_S * 1000.0, "results": summary},
            f,
            indent=2,
        )

    print("\n" + "=" * 100)
    print("                             FIELD CAPTURE VERIFICATION SUMMARY")
    print("=" * 100)
    print(
        f"{'Carrier':<8} | {'Status':<9} | {'Freq(MHz)':<10} | {'GSCN':<6} | {'Off':<5} | "
        f"{'PCI':<5} | {'RSRP':<6} | {'Gain':<6} | {'Peak':<6} | {'Ovf':<3}"
    )
    print("-" * 100)
    all_ok = True
    for row in summary:
        status_str = "OK" if row["ok"] else "SYNC_FAIL"
        if not row["ok"]:
            all_ok = False
        print(
            f"{row['carrier'].upper():<8} | {status_str:<9} | {row['center_freq_mhz']:<10.3f} | "
            f"{str(row['gscn'] if row['gscn'] is not None else '-'):<6} | "
            f"{str(row['ssb_offset'] if row['ssb_offset'] is not None else '-'):<5} | "
            f"{str(row['pci'] if row['pci'] is not None else '-'):<5} | "
            f"{str(row['rsrp_db'] if row['rsrp_db'] is not None else '-'):<6} | "
            f"{row['dump_gain_db']:<6.1f} | {row['peak_int16']:<6} | {row['overflows']:<3}"
        )
    print("=" * 100)
    print(f"Summary saved to: {summary_file}")

    sys.exit(0 if all_ok else 2)


if __name__ == "__main__":
    main()

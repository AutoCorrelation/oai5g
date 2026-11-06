#!/usr/bin/env python3
# SPDX-License-Identifier: CC-BY-4.0
# ==============================================================================
# OpenAirInterface 5G NR-UE KT (Korea Telecom) Band n78 Frequency Scanner
#
# Purpose:
#   Splits the KT 5G NR Band n78 allocation (3.50 GHz ~ 3.60 GHz) into
#   20 candidate center frequencies, executes nr-uesoftmodem sequentially,
#   monitors PHY real-time logs for PSS/SSS detection, GSCN scanning,
#   SSB subcarrier offsets, PBCH decoding, and determines the exact center
#   frequency that successfully completes initial downlink synchronization.
# ==============================================================================

import argparse
import json
import os
import re
import signal
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path


class KTFrequencyScanner:
    def __init__(self, args):
        self.args = args
        self.script_dir = Path(__file__).resolve().parent
        self.repo_root = self.script_dir.parent.parent
        self.modem_bin = self._find_modem_bin()

        # Output directories
        self.timestamp = datetime.now().strftime("%Y%m%d_%H%M%S")
        self.log_dir = Path(self.args.output_dir) / f"kt_scan_{self.timestamp}"
        self.log_dir.mkdir(parents=True, exist_ok=True)

        self.candidates = self._generate_candidates()
        self.results = []
        self.synced_frequencies = []

    def _find_modem_bin(self):
        # Check standard build directory locations
        candidates = [
            self.repo_root / "build" / "nr-uesoftmodem",
            Path("/home/i2coinslab/workspace/openairinterface5g/build/nr-uesoftmodem"),
            Path("/home/i2coinslab/workspace/oai5g/build/nr-uesoftmodem"),
            Path("/home/i2coinslab/workspace/openairinterface5g_log/cmake_targets/ran_build/build/nr-uesoftmodem"),
        ]
        for path in candidates:
            if path.is_file() and os.access(path, os.X_OK):
                return str(path)
        return str(candidates[0])

    def _generate_candidates(self):
        if self.args.custom_freqs:
            freqs = [float(f.strip()) for f in self.args.custom_freqs.split(",")]
            return freqs

        # KT Band n78 allocation in Korea: 3.50 GHz ~ 3.60 GHz (100 MHz bandwidth)
        # Default: 20 candidate center frequencies across [start_freq, end_freq]
        start_f = self.args.start_freq
        end_f = self.args.end_freq
        num = self.args.num_candidates

        if num <= 1:
            return [start_f]

        step = (end_f - start_f) / (num - 1)
        freqs = [start_f + i * step for i in range(num)]
        return freqs

    def check_prerequisites(self):
        if self.args.dry_run:
            print("[INFO] Dry-run mode enabled. Skipping hardware/binary check.")
            return

        if not os.path.isfile(self.modem_bin):
            print(f"[ERROR] nr-uesoftmodem not found at: {self.modem_bin}")
            print("Please build it first or pass valid path.")
            sys.exit(1)

        print(f"[INFO] Using nr-uesoftmodem: {self.modem_bin}")
        print(f"[INFO] Log directory: {self.log_dir}")
        print(f"[INFO] Total KT candidate frequencies: {len(self.candidates)}")

    def build_command(self, freq_hz):
        cmd = [
            self.modem_bin,
            "-C", str(int(freq_hz)),
            "-r", str(int(self.args.prb)),
            "--numerology", str(int(self.args.numerology)),
            "--band", str(int(self.args.band)),
            "--ue-nb-ant-rx", str(self.args.ant_rx),
            "--ue-nb-ant-tx", str(self.args.ant_tx),
            "--ue-rxgain", str(int(self.args.rxgain)),
            "--ue-fo-compensation",  # Carrier frequency offset compensation
            "--non-stop",  # Keep synchronizing continuously
            "--usrp-args", self.args.usrp_args,
        ]

        # Sub-sampling control: only add -E if explicitly requested
        if getattr(self.args, "threequarter_fs", False):
            cmd.append("-E")

        default_conf = self.repo_root / "ci-scripts" / "conf_files" / "nrue.uicc.yaml"
        if default_conf.is_file():
            cmd.extend(["-O", str(default_conf)])

        if getattr(self.args, "ssb", None) is not None:
            cmd.extend(["--ssb", str(self.args.ssb)])
        else:
            cmd.append("--ue-scan-carrier")

        if self.args.sss_threshold is not None:
            cmd.extend(["--sss-threshold", str(self.args.sss_threshold)])

        if self.args.pbch_ch_est is not None:
            cmd.extend(["--pbch-ch-est", str(self.args.pbch_ch_est)])

        if self.args.extra_args:
            cmd.extend(self.args.extra_args.split())

        if self.args.use_sudo and os.geteuid() != 0:
            cmd = ["sudo", "-E", "env", f"PATH={os.environ.get('PATH', '')}"] + cmd

        return cmd

    def evaluate_candidate(self, idx, freq_hz):
        freq_mhz = freq_hz / 1e6
        log_file = self.log_dir / f"candidate_{idx+1:02d}_{freq_mhz:.3f}MHz.log"
        print(f"\n[{idx+1:02d}/{len(self.candidates):02d}] Scanning Center Frequency: {freq_mhz:.3f} MHz ...")

        if self.args.dry_run:
            print(f"  [DRY-RUN] Command: {' '.join(self.build_command(freq_hz))}")
            time.sleep(0.2)
            return {
                "idx": idx + 1,
                "freq_hz": freq_hz,
                "freq_mhz": freq_mhz,
                "status": "DRY_RUN",
                "scanned_gscns": [7850, 7851],
                "detected_gscn": None,
                "ssb_offset": None,
                "pci": None,
                "pss_peak_db": None,
                "pss_avg_db": None,
                "rsrp_db": None,
                "cfo_hz": None,
                "pbch_ok_count": 0,
                "pbch_fail_count": 0,
                "duration_s": 0.2,
                "log_file": str(log_file),
            }

        cmd = self.build_command(freq_hz)

        # Regex patterns
        re_scan_gscn = re.compile(r"Scanning GSCN:\s*(\d+),\s*with SSB offset:\s*(\d+),\s*SSB Freq:\s*([\d\.]+)", re.IGNORECASE)
        re_pss_peak = re.compile(r"nr_synchro_time:\s*Sync source \(nid2\) = (\d+), Peak found at pos \d+, val = (\d+) dB power over signal avg (\d+) dB, ffo (-?\d+)", re.IGNORECASE)
        re_cell_det = re.compile(r"Cell Detected with GSCN:\s*(\d+),\s*SSB SC offset:\s*(\d+),\s*SSB Ref:\s*([\d\.]+),\s*PSS Corr peak:\s*(\d+) dB,\s*PSS Corr Average:\s*(\d+)", re.IGNORECASE)
        re_pbch_ok = re.compile(r"Initial sync: pbch decoded suce?ssfully,\s*ssb index\s*(\d+)", re.IGNORECASE)
        re_pbch_fail = re.compile(r"Initial sync: pbch not decoded", re.IGNORECASE)
        re_pci = re.compile(r"Initial sync successful,\s*PCI:\s*(\d+)", re.IGNORECASE)
        re_rsrp = re.compile(r"pbch rx ok\.\s*rsrp:\s*(-?\d+)\s*dB/RE", re.IGNORECASE)
        re_cfo = re.compile(r"Measured Carrier Frequency offset\s*(-?\d+)\s*Hz", re.IGNORECASE)
        re_synced = re.compile(r"(UE synchronized!|Got synch:|\bIn synch\b)", re.IGNORECASE)
        re_barred = re.compile(r"Cell is barred", re.IGNORECASE)

        scanned_gscns = []
        detected_gscn = None
        ssb_offset = None
        detected_pci = None
        max_pss_peak = None
        max_pss_avg = None
        best_rsrp = None
        measured_cfo = None
        pbch_ok_count = 0
        pbch_fail_count = 0
        is_synced = False
        is_barred = False
        sync_time = None

        start_time = time.time()
        env = os.environ.copy()
        build_dir = str(Path(self.modem_bin).parent)
        existing_ld = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = f"{build_dir}:{existing_ld}" if existing_ld else build_dir

        proc = None
        with open(log_file, "w", encoding="utf-8") as lf:
            lf.write(f"# KT Scanner Log: Candidate {idx+1} | Freq: {freq_mhz} MHz\n")
            lf.write(f"# Command: {' '.join(cmd)}\n")
            lf.write(f"# Start: {datetime.now().isoformat()}\n\n")

            try:
                proc = subprocess.Popen(
                    cmd,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                    bufsize=1,
                    cwd=build_dir,
                    env=env
                )

                while True:
                    elapsed = time.time() - start_time
                    if elapsed >= self.args.dwell_time:
                        break

                    line = proc.stdout.readline()
                    if not line and proc.poll() is not None:
                        break
                    if not line:
                        time.sleep(0.02)
                        continue

                    lf.write(line)
                    lf.flush()
                    # Strip ANSI escape codes
                    line_str = re.sub(r'\x1b\[[0-9;]*[a-zA-Z]', '', line.strip())

                    # Extract GSCN scan candidates
                    m_gscn = re_scan_gscn.search(line_str)
                    if m_gscn:
                        gscn_id = int(m_gscn.group(1))
                        if gscn_id not in [g["gscn"] for g in scanned_gscns]:
                            scanned_gscns.append({
                                "gscn": gscn_id,
                                "offset": int(m_gscn.group(2)),
                                "freq": float(m_gscn.group(3))
                            })

                    # Extract PSS correlation
                    m_pss = re_pss_peak.search(line_str)
                    if m_pss:
                        peak_val = int(m_pss.group(2))
                        avg_val = int(m_pss.group(3))
                        if max_pss_peak is None or peak_val > max_pss_peak:
                            max_pss_peak = peak_val
                            max_pss_avg = avg_val

                    # Extract Cell Detection
                    m_det = re_cell_det.search(line_str)
                    if m_det:
                        detected_gscn = int(m_det.group(1))
                        ssb_offset = int(m_det.group(2))
                        if max_pss_peak is None:
                            max_pss_peak = int(m_det.group(4))
                            max_pss_avg = int(m_det.group(5))

                    # Extract PBCH decode
                    if re_pbch_ok.search(line_str):
                        pbch_ok_count += 1
                    elif re_pbch_fail.search(line_str):
                        pbch_fail_count += 1

                    # Extract PCI
                    m_pci = re_pci.search(line_str)
                    if m_pci:
                        detected_pci = int(m_pci.group(1))

                    # Extract RSRP
                    m_rsrp = re_rsrp.search(line_str)
                    if m_rsrp:
                        best_rsrp = int(m_rsrp.group(1))

                    # Extract CFO
                    m_cfo = re_cfo.search(line_str)
                    if m_cfo:
                        measured_cfo = int(m_cfo.group(1))

                    # Check Sync state
                    if re_synced.search(line_str):
                        is_synced = True
                        if sync_time is None:
                            sync_time = time.time()

                    # Check cellBarred
                    if re_barred.search(line_str):
                        is_barred = True

                    # Early exit condition if sync achieved and requested
                    if self.args.early_stop_candidate:
                        if is_synced and detected_pci is not None:
                            print(f"  -> Full sync (PCI {detected_pci}) confirmed! Completing candidate.")
                            break
                        elif sync_time is not None and (time.time() - sync_time) >= 3.0:
                            print(f"  -> Early sync confirmed for {freq_mhz:.3f} MHz! Completing candidate.")
                            break

            finally:
                if proc:
                    try:
                        proc.send_signal(signal.SIGINT)
                        proc.wait(timeout=2)
                    except Exception:
                        proc.kill()

        duration = time.time() - start_time

        # Determine status
        if is_synced or pbch_ok_count > 0:
            status = "SYNC_LOCKED" if is_synced else "PBCH_DECODED"
        elif max_pss_peak and (max_pss_peak - (max_pss_avg or 0) >= 20):
            status = "PSS_FOUND"
        else:
            status = "NO_SIGNAL"

        result = {
            "idx": idx + 1,
            "freq_hz": freq_hz,
            "freq_mhz": freq_mhz,
            "status": status,
            "is_synced": is_synced,
            "is_barred": is_barred,
            "scanned_gscns": [g["gscn"] for g in scanned_gscns],
            "detected_gscn": detected_gscn,
            "ssb_offset": ssb_offset,
            "pci": detected_pci,
            "pss_peak_db": max_pss_peak,
            "pss_avg_db": max_pss_avg,
            "rsrp_db": best_rsrp,
            "cfo_hz": measured_cfo,
            "pbch_ok_count": pbch_ok_count,
            "pbch_fail_count": pbch_fail_count,
            "duration_s": round(duration, 2),
            "log_file": str(log_file),
        }

        # Print candidate outcome
        pci_str = f"PCI: {detected_pci}" if detected_pci is not None else "PCI: --"
        gscn_str = f"GSCN: {detected_gscn}" if detected_gscn is not None else "GSCN: --"
        offset_str = f"Offset: {ssb_offset}" if ssb_offset is not None else "Offset: --"
        peak_str = f"PSS Peak: {max_pss_peak} dB" if max_pss_peak is not None else "PSS: None"
        pbch_str = f"PBCH OK: {pbch_ok_count}"

        print(f"  Result: [{status:<12s}] {gscn_str} | {offset_str} | {pci_str} | {peak_str} | {pbch_str}")

        if status in ["SYNC_LOCKED", "PBCH_DECODED"]:
            self.synced_frequencies.append(result)

        return result

    def run(self):
        self.check_prerequisites()

        print("=" * 80)
        print("          KT 5G NR Band n78 Automated Frequency Sweeper & Sync Task")
        print("=" * 80)
        print(f" Frequency Range : {self.args.start_freq / 1e6:.3f} MHz ~ {self.args.end_freq / 1e6:.3f} MHz")
        print(f" Candidates      : {len(self.candidates)} points (Step: ~{(self.candidates[1] - self.candidates[0])/1e6:.3f} MHz)" if len(self.candidates) > 1 else "1 point")
        print(f" Dwell Time      : {self.args.dwell_time}s per candidate")
        print(f" Channel Est     : {'LMMSE' if self.args.pbch_ch_est == 1 else 'Legacy FIR'}")
        print(f" RX Gain / Ant   : {self.args.rxgain} dB / 1x1 SISO (ANT 1)")
        fft_str = "768 (3/4 subsampling, 23.04 Msps)" if getattr(self.args, "threequarter_fs", False) else "1024 (Full sampling 30.72 Msps, No Subsampling)"
        print(f" FFT Size        : {fft_str}")
        print("=" * 80)

        for idx, freq_hz in enumerate(self.candidates):
            res = self.evaluate_candidate(idx, freq_hz)
            self.results.append(res)

            if self.args.stop_on_first_sync and res["status"] in ["SYNC_LOCKED", "PBCH_DECODED"]:
                print(f"\n[INFO] Valid KT synchronization locked at {res['freq_mhz']:.3f} MHz! Stopping sweep.")
                break

            # Brief pause between hardware re-tunes
            if not self.args.dry_run and idx < len(self.candidates) - 1:
                time.sleep(0.5)

        self.print_final_report()
        self.save_artifacts()

    def print_final_report(self):
        print("\n" + "=" * 90)
        print("                        KT 5G NR BAND n78 SWEEP FINAL SUMMARY")
        print("=" * 90)
        print(f"{'Idx':<4} | {'Freq (MHz)':<11} | {'Status':<13} | {'GSCN':<6} | {'Offset':<7} | {'PCI':<5} | {'PSS Peak':<9} | {'PBCH OK':<8} | {'CFO (Hz)':<8}")
        print("-" * 90)

        for r in self.results:
            idx = r["idx"]
            freq = f"{r['freq_mhz']:.3f}"
            status = r["status"]
            gscn = str(r["detected_gscn"]) if r["detected_gscn"] is not None else "-"
            offset = str(r["ssb_offset"]) if r["ssb_offset"] is not None else "-"
            pci = str(r["pci"]) if r["pci"] is not None else "-"
            pss = f"{r['pss_peak_db']} dB" if r["pss_peak_db"] is not None else "-"
            pbch = str(r["pbch_ok_count"])
            cfo = str(r["cfo_hz"]) if r["cfo_hz"] is not None else "-"

            highlight = "  <-- SYNC" if status in ["SYNC_LOCKED", "PBCH_DECODED"] else ""
            print(f"{idx:<4} | {freq:<11} | {status:<13} | {gscn:<6} | {offset:<7} | {pci:<5} | {pss:<9} | {pbch:<8} | {cfo:<8}{highlight}")

        print("=" * 90)

        if self.synced_frequencies:
            print("\n [SUCCESS] Identified Synchronized KT Center Frequency / Cell:")
            for s in self.synced_frequencies:
                print(f"   * Center Frequency : {s['freq_mhz']:.3f} MHz ({int(s['freq_hz'])} Hz)")
                print(f"   * Physical Cell ID : {s['pci']}")
                print(f"   * Detected GSCN    : {s['detected_gscn']}")
                print(f"   * SSB SC Offset    : {s['ssb_offset']}")
                print(f"   * Measured CFO     : {s['cfo_hz']} Hz")
                print(f"   * RSRP             : {s['rsrp_db']} dB/RE")
                print(f"   * Log File         : {s['log_file']}")
        else:
            print("\n [NOTICE] No candidate completed full initial synchronization.")
            print(" Suggestions:")
            print("   1. Check antenna connection on USRP B210 RX2 port.")
            print("   2. Increase RX Gain (--rxgain 110 ~ 125).")
            print("   3. Increase dwell time (--dwell-time 15).")
            print("   4. Verify if KT 5G n78 signal is active at the current indoor/outdoor location.")
        print("=" * 90)

    def save_artifacts(self):
        json_file = self.log_dir / "kt_scan_results.json"
        with open(json_file, "w", encoding="utf-8") as f:
            json.dump({
                "timestamp": self.timestamp,
                "band": self.args.band,
                "candidates_count": len(self.candidates),
                "synced_count": len(self.synced_frequencies),
                "synced_candidates": self.synced_frequencies,
                "all_results": self.results,
            }, f, indent=2, ensure_ascii=False)

        md_file = self.log_dir / f"kt_scan_report_{self.timestamp}.md"
        with open(md_file, "w", encoding="utf-8") as f:
            f.write(f"# KT 5G NR Band n78 주파수 스위프 및 다운링크 동기화 측정 보고서\n\n")
            f.write(f"- **측정 일시**: {datetime.now().strftime('%Y-%m-%d %H:%M:%S')}\n")
            f.write(f"- **대상 대역**: 3GPP Band n78 (KT 3.50 GHz ~ 3.60 GHz)\n")
            f.write(f"- **주파수 후보 수**: {len(self.candidates)}개 지점\n")
            fft_str = "3/4 서브샘플링(23.04 Msps, FFT 768)" if getattr(self.args, "threequarter_fs", False) else "서브샘플링 없음(정규 30.72 Msps, FFT size 1024)"
            f.write(f"- **단말 설정**: 51 PRB @ 30kHz SCS, 1x1 단일 안테나, {fft_str}, RX Gain {self.args.rxgain} dB\n\n")

            if self.synced_frequencies:
                f.write(f"## 1. 동기화 성공 KT 기지국 파라미터 요약\n\n")
                f.write(f"| 파라미터 | 최적 측정값 | 설명 |\n")
                f.write(f"| :--- | :--- | :--- |\n")
                best = self.synced_frequencies[0]
                f.write(f"| **동기 완료 중심주파수** | `{best['freq_mhz']:.3f} MHz` | `{int(best['freq_hz'])} Hz` |\n")
                f.write(f"| **검출 GSCN** | `{best['detected_gscn']}` | SSB 동기 래스터 번호 |\n")
                f.write(f"| **SSB Subcarrier Offset** | `{best['ssb_offset']}` | 캐리어 중심과 SSB 중심 간격 |\n")
                f.write(f"| **물리 셀 ID (PCI)** | `{best['pci']}` | 물리 계층 셀 식별자 |\n")
                f.write(f"| **PSS 상관 피크 전력** | `{best['pss_peak_db']} dB` | 잡음({best['pss_avg_db']} dB) 대비 마진 |\n")
                f.write(f"| **수신 RSRP** | `{best['rsrp_db']} dB/RE` | 수신 기준 신호 수신 전력 |\n")
                f.write(f"| **반송파 주파수 오프셋 (CFO)** | `{best['cfo_hz']} Hz` | 수신기 오실레이터 편차 |\n\n")
            else:
                f.write(f"## 1. 동기화 측정 요약\n\n전체 20개 후보 중 완전 동기화(Initial Sync Successful)를 달성한 지점이 감지되지 않았습니다.\n\n")

            f.write(f"## 2. 전체 20개 후보 측정 결과표\n\n")
            f.write(f"| 번호 | 중심 주파수 (MHz) | 동기화 상태 | GSCN | SSB Offset | PCI | PSS Peak | PBCH 성공 | CFO (Hz) |\n")
            f.write(f"| :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |\n")
            for r in self.results:
                status_icon = "✅ SYNC" if r["status"] in ["SYNC_LOCKED", "PBCH_DECODED"] else ("⚠️ PSS" if r["status"] == "PSS_FOUND" else "❌ NO_SIG")
                f.write(f"| {r['idx']} | {r['freq_mhz']:.3f} | {status_icon} | {r['detected_gscn'] or '-'} | {r['ssb_offset'] or '-'} | {r['pci'] or '-'} | {r['pss_peak_db'] or '-'} | {r['pbch_ok_count']} | {r['cfo_hz'] or '-'} |\n")

        print(f"\n[INFO] Measurement artifacts saved to:")
        print(f"  * JSON : {json_file}")
        print(f"  * Report: {md_file}")


def main():
    parser = argparse.ArgumentParser(
        description="KT 5G NR Band n78 20-Frequency Candidate Sweep & Downlink Sync Detector"
    )
    # Frequency range: KT Band n78 is 3500 MHz ~ 3600 MHz
    parser.add_argument("--start-freq", type=float, default=3502500000.0,
                        help="Start center frequency in Hz (default: 3502.5 MHz)")
    parser.add_argument("--end-freq", type=float, default=3597500000.0,
                        help="End center frequency in Hz (default: 3597.5 MHz)")
    parser.add_argument("-n", "--num-candidates", type=int, default=20,
                        help="Number of candidate frequency divisions (default: 20)")
    parser.add_argument("--custom-freqs", type=str, default=None,
                        help="Comma-separated custom frequencies in Hz (overrides start/end)")

    # Modem parameters
    parser.add_argument("-r", "--prb", type=int, default=51,
                        help="Number of DL PRBs (default: 51 = 18.36 MHz)")
    parser.add_argument("-m", "--numerology", type=int, default=1,
                        help="Numerology: 1 (30 kHz SCS, default: 1)")
    parser.add_argument("-b", "--band", type=int, default=78,
                        help="3GPP Operating Band (default: 78)")
    parser.add_argument("-g", "--rxgain", type=float, default=64.0,
                        help="UE RX gain in dB (default: 64.0)")
    parser.add_argument("--ssb", type=int, default=None,
                        help="SSB start subcarrier offset (e.g. 210, 90). If omitted, --ue-scan-carrier is used.")
    parser.add_argument("--sss-threshold", type=int, default=None,
                        help="SSS correlation threshold (optional)")
    parser.add_argument("--pbch-ch-est", type=int, default=None, choices=[0, 1],
                        help="PBCH channel estimation: 0=FIR, 1=LMMSE (optional)")
    parser.add_argument("-E", "--threequarter-fs", dest="threequarter_fs", action="store_true", default=False,
                        help="Enable 3/4 sub-sampling (23.04 Msps, FFT 768). Default is False (Full rate 30.72 Msps, FFT 1024, no sub-sampling)")
    parser.add_argument("--ant-rx", type=int, default=1, choices=[1, 2],
                        help="Number of RX antennas (default: 1)")
    parser.add_argument("--ant-tx", type=int, default=1, choices=[1, 2],
                        help="Number of TX antennas (default: 1)")
    parser.add_argument("--usrp-args", type=str, default="type=b200",
                        help="USRP device args (default: type=b200)")

    # Execution controls
    parser.add_argument("-d", "--dwell-time", type=float, default=10.0,
                        help="Dwell time in seconds per candidate frequency (default: 10.0)")
    parser.add_argument("--early-stop-candidate", action="store_true", default=True,
                        help="Stop candidate dwell early once sync or 3+ PBCH decodes are confirmed")
    parser.add_argument("--stop-on-first-sync", action="store_true", default=False,
                        help="Stop overall 20-candidate sweep immediately after the first successful sync")
    parser.add_argument("--dry-run", action="store_true", default=False,
                        help="Perform dry run without invoking hardware or nr-uesoftmodem")
    parser.add_argument("--use-sudo", action="store_true", default=False,
                        help="Run nr-uesoftmodem with sudo")
    parser.add_argument("-o", "--output-dir", type=str, default="./logs",
                        help="Base directory for log outputs (default: ./logs)")
    parser.add_argument("--extra-args", type=str, default="",
                        help="Extra CLI args passed directly to nr-uesoftmodem")

    args = parser.parse_args()
    scanner = KTFrequencyScanner(args)
    scanner.run()


if __name__ == "__main__":
    main()

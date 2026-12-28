#!/usr/bin/env python3
# SPDX-License-Identifier: CC-BY-4.0
# ==============================================================================
# OpenAirInterface 5G NR-UE USRP B210 PBCH Decoding CRC Check Evaluator
#
# Purpose:
#   Runs nr-uesoftmodem with USRP B210 (1x1 SISO configuration) to capture
#   live over-the-air gNB signals, attempts initial synchronization
#   (PSS -> SSS -> PBCH DM-RS -> PBCH polar decoding), and evaluates
#   the PBCH CRC check success rate in real-time.
# ==============================================================================

import argparse
import os
import re
import signal
import subprocess
import sys
import time
from datetime import datetime

class PBCHEvaluator:
    def __init__(self, args):
        self.args = args
        self.repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
        self.build_dir = os.path.join(self.repo_root, args.build_dir)
        self.modem_bin = os.path.join(self.build_dir, "nr-uesoftmodem")
        
        self.total_attempts = 0
        self.crc_passed = 0
        self.crc_failed = 0
        self.fail_reasons = {}
        self.detected_cells = {}
        self.last_rsrp = None
        self.last_cfo = None
        self.start_time = None
        self.stop_requested = False

    def check_prerequisites(self):
        if not os.path.isfile(self.modem_bin):
            print(f"[ERROR] nr-uesoftmodem not found at: {self.modem_bin}")
            print("Please build it first: cd build && ninja nr-uesoftmodem oai_usrpdevif")
            sys.exit(1)

        usrp_lib = os.path.join(self.build_dir, "liboai_device.so")
        if not os.path.exists(usrp_lib):
            print(f"[ERROR] USRP library not found at: {usrp_lib}")
            print("Please build it first: cd build && ninja oai_usrpdevif")
            sys.exit(1)

    def build_command(self):
        ant_tx = self.args.ant_tx if getattr(self.args, "ant_tx", None) is not None else self.args.ant_rx
        cmd = [
            self.modem_bin,
            "-C", str(int(self.args.freq)),
            "-r", str(int(self.args.prb)),
            "--numerology", str(int(self.args.numerology)),
            "--band", str(int(self.args.band)),
            "--ue-nb-ant-rx", str(self.args.ant_rx),
            "--ue-nb-ant-tx", str(ant_tx),
            "--ue-rxgain", str(int(self.args.rxgain)),
            "--ue-fo-compensation",  # Carrier frequency offset compensation
            "--non-stop",  # Keep synchronizing even if PBCH fails consecutively
            "--usrp-args", self.args.usrp_args,
        ]
        if not getattr(self.args, "no_threequarter_fs", False):
            cmd.append("-E")

        if self.args.conf and os.path.exists(self.args.conf):
            cmd.extend(["-O", self.args.conf])
        else:
            default_conf = os.path.join(self.repo_root, "ci-scripts", "conf_files", "nrue.uicc.yaml")
            if os.path.exists(default_conf):
                cmd.extend(["-O", default_conf])

        if self.args.ssb is not None:
            cmd.extend(["--ssb", str(self.args.ssb)])
        elif self.args.scan:
            cmd.append("--ue-scan-carrier")

        if self.args.sss_threshold is not None:
            cmd.extend(["--sss-threshold", str(self.args.sss_threshold)])

        if getattr(self.args, "pbch_ch_est", 0) != 0:
            cmd.extend(["--pbch-ch-est", str(self.args.pbch_ch_est)])

        if self.args.extra_args:
            cmd.extend(self.args.extra_args.split())

        if self.args.use_sudo and os.geteuid() != 0:
            cmd = ["sudo", "-E", "env", f"PATH={os.environ.get('PATH', '')}"] + cmd

        return cmd

    def print_summary(self):
        elapsed = time.time() - self.start_time if self.start_time else 0
        success_rate = (self.crc_passed / self.total_attempts * 100.0) if self.total_attempts > 0 else 0.0

        print("\n" + "=" * 74)
        print("           OAI 5G NR-UE USRP B210 PBCH CRC CHECK EVALUATION REPORT")
        print("=" * 74)
        print(f" Measurement Duration   : {elapsed:.1f} s")
        print(f" Target Frequency       : {self.args.freq / 1e6:.3f} MHz (Band n{self.args.band})")
        print(f" PRB / Numerology       : {self.args.prb} PRBs / mu={self.args.numerology}")
        ant_tx = self.args.ant_tx if getattr(self.args, "ant_tx", None) is not None else self.args.ant_rx
        ant_mode = "MIMO/MRC" if self.args.ant_rx > 1 else "SISO"
        print(f" Antenna Configuration  : {self.args.ant_rx}x{ant_tx} {ant_mode} (USRP B210)")
        print(f" RX Gain                : {self.args.rxgain} dB")
        if getattr(self.args, "ce_mode", None):
            ch_est_name = self.args.ce_mode
        else:
            ch_est_name = "LMMSE" if getattr(self.args, "pbch_ch_est", 0) == 1 else "FIR (Legacy)"
        print(f" Channel Estimation     : {ch_est_name}")
        print("-" * 74)
        print(f" Total PBCH Attempts    : {self.total_attempts}")
        print(f" CRC Check Passed       : {self.crc_passed}")
        print(f" CRC Check Failed       : {self.crc_failed}")
        print(f" PBCH CRC Success Rate  : {success_rate:.2f} %")
        if self.fail_reasons:
            print("-" * 74)
            print(" Failure Reason Breakdown:")
            reason_desc = {
                "POLAR_CRC_FAIL": "Polar CRC-24C check mismatch (Low SNR / channel estimation error)",
                "PSS_NOT_FOUND":  "PSS peak below threshold (Signal weak / severe CFO drift)",
                "SSS_NOT_FOUND":  "SSS correlation / PCI identification failed (Timing error)",
            }
            for reason, count in sorted(self.fail_reasons.items(), key=lambda x: -x[1]):
                pct = (count / self.crc_failed * 100.0) if self.crc_failed > 0 else 0.0
                desc = reason_desc.get(reason, reason)
                print(f"   - {reason:<16s} : {count:4d} times ({pct:5.1f} %) [{desc}]")
        print("-" * 74)
        if self.detected_cells:
            print(" Detected Cells (PCI -> Count):")
            for pci, count in sorted(self.detected_cells.items()):
                mark = " *** TARGET PCI MATCHED ***" if self.args.target_pci == pci else ""
                print(f"   - PCI {pci:3d} : {count} times{mark}")
        else:
            print(" Detected Cells         : None detected (Check frequency/gain/antenna)")

        if self.last_rsrp is not None:
            print(f" Last Measured RSRP     : {self.last_rsrp} dB/RE")
        if self.last_cfo is not None:
            print(f" Last Measured CFO      : {self.last_cfo} Hz")
        print("=" * 74)

    def run(self):
        self.check_prerequisites()
        cmd = self.build_command()

        print("=" * 74)
        print(" Starting OAI 5G NR PBCH Decoding CRC Evaluation with USRP B210")
        print(f" Downlink Carrier Frequency : {self.args.freq / 1e6:.3f} MHz")
        print(f" DL Bandwidth / Numerology  : {self.args.prb} PRBs / mu={self.args.numerology}")
        print(f" RX Gain / Antennas         : {self.args.rxgain} dB / 1x1 SISO")
        print(f" Target USRP                : {self.args.usrp_args}")
        print(f" Max Duration               : {self.args.duration} s" if self.args.duration > 0 else " Max Duration: Unlimited (Ctrl+C to stop)")
        print(" Command:")
        print("   " + " ".join(cmd))
        print("=" * 74)

        self.start_time = time.time()

        env = os.environ.copy()
        build_dir = self.build_dir
        existing_ld = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = f"{build_dir}:{existing_ld}" if existing_ld else build_dir
        if getattr(self.args, "ce_mode", None):
            env["OAI_PBCH_CE_MODE"] = self.args.ce_mode

        proc = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            cwd=build_dir,
            env=env
        )

        def signal_handler(sig, frame):
            print("\n[INFO] Interrupt received. Stopping evaluation gracefully...")
            self.stop_requested = True
            try:
                proc.send_signal(signal.SIGINT)
            except Exception:
                pass

        signal.signal(signal.SIGINT, signal_handler)
        signal.signal(signal.SIGTERM, signal_handler)

        re_pbch_ok = re.compile(r"Initial sync: pbch decoded suce?ssfully,\s*ssb index\s*(\d+)", re.IGNORECASE)
        re_pbch_fail = re.compile(r"Initial sync: pbch not decoded", re.IGNORECASE)
        re_fail_reason = re.compile(r"\[REASON:\s*([A-Z_]+)\](?:,\s*(.*))?", re.IGNORECASE)
        re_pci_ok = re.compile(r"Initial sync successful,\s*PCI:\s*(\d+)", re.IGNORECASE)
        re_rsrp = re.compile(r"pbch rx ok\.\s*rsrp:\s*(-?\d+)\s*dB/RE", re.IGNORECASE)
        re_cfo = re.compile(r"Measured Carrier Frequency offset\s*(-?\d+)\s*Hz", re.IGNORECASE)

        try:
            for line in proc.stdout:
                line_str = line.strip()

                # Check duration limit
                if self.args.duration > 0 and (time.time() - self.start_time) >= self.args.duration:
                    print(f"\n[INFO] Reached requested duration of {self.args.duration}s.")
                    break

                # Parse PBCH Success
                m_ok = re_pbch_ok.search(line_str)
                if m_ok:
                    self.total_attempts += 1
                    self.crc_passed += 1
                    ssb_idx = int(m_ok.group(1))
                    rate = (self.crc_passed / self.total_attempts) * 100.0
                    now_str = datetime.now().strftime("%H:%M:%S.%f")[:-3]
                    print(f"[{now_str}] [CRC PASS] SSB idx: {ssb_idx} | Total: {self.total_attempts:4d} | Pass: {self.crc_passed:4d} | Rate: {rate:6.2f}%")
                    continue

                # Parse PBCH Failure
                m_fail = re_pbch_fail.search(line_str)
                if m_fail:
                    self.total_attempts += 1
                    self.crc_failed += 1
                    rate = (self.crc_passed / self.total_attempts) * 100.0
                    now_str = datetime.now().strftime("%H:%M:%S.%f")[:-3]

                    m_reason = re_fail_reason.search(line_str)
                    if m_reason:
                        reason = m_reason.group(1).upper()
                        extra = f" ({m_reason.group(2).strip()})" if m_reason.group(2) else ""
                    else:
                        reason = "POLAR_CRC_FAIL"
                        extra = ""

                    self.fail_reasons[reason] = self.fail_reasons.get(reason, 0) + 1
                    print(f"[{now_str}] [CRC FAIL] Reason: {reason:<14s}{extra} | Total: {self.total_attempts:4d} | Pass: {self.crc_passed:4d} | Rate: {rate:6.2f}%")
                    continue

                # Parse PCI
                m_pci = re_pci_ok.search(line_str)
                if m_pci:
                    pci = int(m_pci.group(1))
                    self.detected_cells[pci] = self.detected_cells.get(pci, 0) + 1
                    match_info = f" [TARGET PCI {self.args.target_pci} MATCHED!]" if (self.args.target_pci and self.args.target_pci == pci) else ""
                    print(f"  >>> Cell Detected! Physical Cell ID (PCI): {pci}{match_info}")
                    continue

                # Parse RSRP
                m_rsrp = re_rsrp.search(line_str)
                if m_rsrp:
                    self.last_rsrp = int(m_rsrp.group(1))

                # Parse CFO
                m_cfo = re_cfo.search(line_str)
                if m_cfo:
                    self.last_cfo = int(m_cfo.group(1))

                # Optional debug logging for UHD / sync issues
                if any(k in line_str for k in ["UHD", "overflow", "Got synch", "synch retry", "synch Failed"]):
                    print(f"  [LOG] {line_str}")

                if self.stop_requested:
                    break

        except KeyboardInterrupt:
            pass
        finally:
            try:
                proc.send_signal(signal.SIGINT)
                proc.wait(timeout=3)
            except Exception:
                proc.kill()

            self.print_summary()


def main():
    parser = argparse.ArgumentParser(
        description="OAI 5G NR-UE USRP B210 PBCH Decoding CRC Check Success Rate Evaluator"
    )
    parser.add_argument("-C", "--freq", type=float, default=3600000000.0,
                        help="Downlink Carrier Center Frequency in Hz (default: 3600000000 = 3.6 GHz)")
    parser.add_argument("-r", "--prb", type=int, default=106,
                        help="Number of DL PRBs (default: 106)")
    parser.add_argument("-m", "--numerology", type=int, default=1, choices=[0, 1, 2, 3],
                        help="Numerology index: 0 (15kHz), 1 (30kHz) (default: 1)")
    parser.add_argument("-b", "--band", type=int, default=78,
                        help="3GPP Operating Band (default: 78)")
    parser.add_argument("-g", "--rxgain", type=float, default=74.0,
                        help="UE RX gain in dB (B210 PGA max is 76dB, default: 74.0)")
    parser.add_argument("--ssb", type=int, default=None,
                        help="SSB start subcarrier offset (e.g. 90, 516). If omitted, --scan is used.")
    parser.add_argument("--sss-threshold", type=int, default=None,
                        help="SSS detection threshold (e.g. 800, 1000)")
    parser.add_argument("--target-pci", type=int, default=None,
                        help="Target Physical Cell ID to monitor/highlight (e.g. 508)")
    parser.add_argument("--scan", action="store_true", default=True,
                        help="Scan all GSCNs in current bandwidth (default: True)")
    parser.add_argument("--duration", type=int, default=60,
                        help="Evaluation duration in seconds (default: 60, 0 for infinite)")
    parser.add_argument("--usrp-args", type=str, default="type=b200",
                        help="USRP device identification arguments (default: type=b200)")
    parser.add_argument("-O", "--conf", type=str, default=None,
                        help="Path to UE config file (optional)")
    parser.add_argument("--sudo", dest="use_sudo", action="store_true", default=False,
                        help="Run modem executable with sudo for real-time priority (default: False)")
    parser.add_argument("--ant", "--ant-rx", dest="ant_rx", type=int, default=1, choices=[1, 2],
                        help="Number of RX antennas (1 or 2, default: 1)")
    parser.add_argument("--ant-tx", dest="ant_tx", type=int, default=None, choices=[1, 2],
                        help="Number of TX antennas (1 or 2, default: same as RX)")
    parser.add_argument("--pbch-ch-est", type=int, default=0, choices=[0, 1],
                        help="PBCH channel estimation algorithm: 0=legacy FIR, 1=LMMSE (default: 0)")
    parser.add_argument("--ce-mode", type=str, default=None,
                        choices=["fir", "yednn", "sp_l1", "sp_l2", "mlp_mixer",
                                 "spectral_delay_12x3", "phase_equiv_hybrid", "u1_wiener_dc"],
                        help="OAI_PBCH_CE_MODE selector for AI/FIR PBCH channel estimation")
    parser.add_argument("--build-dir", type=str, default="build",
                        help="Build directory containing nr-uesoftmodem (default: build)")
    parser.add_argument("--no-threequarter-fs", action="store_true", default=False,
                        help="Disable -E (3/4 sampling), recommended for 51 PRB (30.72 MSps)")
    parser.add_argument("--extra-args", type=str, default="",
                        help="Additional arguments to pass to nr-uesoftmodem")

    args = parser.parse_args()
    evaluator = PBCHEvaluator(args)
    evaluator.run()


if __name__ == "__main__":
    main()

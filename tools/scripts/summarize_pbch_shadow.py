#!/usr/bin/env python3
# SPDX-License-Identifier: CC-BY-4.0
"""Summarize paired OAI PBCH shadow evaluation CSV file(s).

Handles both the current schema (rx_gain_dB, raw_rsrp_dB, rsrp_dBm, sinr_dB)
and legacy CSVs (inferring rx_gain from filename and raw_rsrp_dB from sibling
shadow_g*.log when available).

Outputs:
  - Per-gain linearity check (LINEAR vs FLOOR-CLAMPED) & pass-rate table
  - Per-file (optional) and combined summary with latency & McNemar p-values
  - Separate LINEAR-only and FLOOR-only combined summaries when mixed
  - SINR-binned (or RSRP-binned for legacy CSVs) CRC pass rate
  - 7x7 paired win/loss matrix
"""

import argparse
import csv
import math
import os
import re
import sys

RE_GAIN_FROM_NAME = re.compile(r"shadow_g([0-9]+(?:\.[0-9]+)?)\.csv$")
RE_LOG_RAW_RSRP = re.compile(r"pbch rx ok\.\s*rsrp:(-?\d+)\s*dB/RE", re.IGNORECASE)
RE_LOG_INIT_FAIL = re.compile(r"synch Failed:", re.IGNORECASE)
RE_LOG_OVF = re.compile(r"overflow|^O+$", re.IGNORECASE)


def mcnemar_exact_p(b: int, c: int) -> float:
    n = b + c
    if n == 0:
        return 1.0
    k = min(b, c)
    log_half_n = -n * math.log(2.0)
    tail = sum(
        math.exp(math.lgamma(n + 1) - math.lgamma(i + 1) - math.lgamma(n - i + 1) + log_half_n)
        for i in range(k + 1)
    )
    return min(1.0, 2.0 * tail)


def percentile(vals, p):
    if not vals:
        return 0.0
    s = sorted(vals)
    idx = min(len(s) - 1, int(len(s) * p))
    return s[idx]


def parse_sibling_log(csv_path: str):
    log_path = os.path.splitext(csv_path)[0] + ".log"
    if not os.path.isfile(log_path):
        return None, 0, 0
    raw_rsrp = None
    init_fail = 0
    ovf = 0
    with open(log_path, errors="replace") as f:
        for line in f:
            if "OBye." in line:
                continue
            if raw_rsrp is None:
                m = RE_LOG_RAW_RSRP.search(line)
                if m:
                    raw_rsrp = float(m.group(1))
            if RE_LOG_INIT_FAIL.search(line):
                init_fail += 1
            if RE_LOG_OVF.search(line.strip()):
                ovf += 1
    return raw_rsrp, init_fail, ovf


def classify_regime(raw_rsrp_avg, floor_db: float):
    if raw_rsrp_avg is None:
        return "UNKNOWN"
    return "FLOOR" if raw_rsrp_avg <= floor_db else "LINEAR"


def load_csv(path: str, floor_db: float):
    if not os.path.isfile(path) or os.path.getsize(path) == 0:
        return None
    with open(path, newline="") as f:
        reader = csv.DictReader(f)
        if not reader.fieldnames:
            return None
        modes = [col[len("ok_"):] for col in reader.fieldnames if col.startswith("ok_")]
        rows = list(reader)
    if not rows:
        return None

    log_raw_rsrp, init_fail, ovf = parse_sibling_log(path)
    m_gain = RE_GAIN_FROM_NAME.search(os.path.basename(path))
    fallback_gain = float(m_gain.group(1)) if m_gain else None

    has_gain = "rx_gain_dB" in reader.fieldnames
    has_raw = "raw_rsrp_dB" in reader.fieldnames
    has_sinr = "sinr_dB" in reader.fieldnames

    for r in rows:
        if not has_gain and fallback_gain is not None:
            r["rx_gain_dB"] = str(fallback_gain)
        if not has_raw and log_raw_rsrp is not None:
            r["raw_rsrp_dB"] = str(log_raw_rsrp)

    gains = [float(r["rx_gain_dB"]) for r in rows if r.get("rx_gain_dB")]
    raws = [float(r["raw_rsrp_dB"]) for r in rows if r.get("raw_rsrp_dB")]
    sinrs = [float(r["sinr_dB"]) for r in rows if r.get("sinr_dB")] if has_sinr else []
    rsrps = [int(r["rsrp_dBm"]) for r in rows]

    raw_avg = sum(raws) / len(raws) if raws else None
    regime = classify_regime(raw_avg, floor_db)
    for r in rows:
        r["_regime"] = regime

    return {
        "name": os.path.basename(path),
        "path": path,
        "modes": modes,
        "rows": rows,
        "n": len(rows),
        "gain_avg": sum(gains) / len(gains) if gains else None,
        "raw_avg": raw_avg,
        "rsrp_avg": sum(rsrps) / len(rsrps),
        "sinr_avg": sum(sinrs) / len(sinrs) if sinrs else None,
        "has_sinr": has_sinr,
        "regime": regime,
        "init_fail": init_fail,
        "ovf": ovf,
    }


def print_linearity_table(entries, modes, floor_db: float):
    print(f"=== Per-Gain Linearity & Pass-Rate Overview (floor threshold: raw_rsrp <= {floor_db:.1f} dB/RE) ===")
    short = [m[:10] for m in modes]
    hdr = (
        f"{'Gain':>5} | {'N':>4} | {'raw_rsrp':>8} | {'rsrp_dBm':>8} | {'rsrp+g':>6} | "
        f"{'sinr':>5} | {'Regime':<6} | {'ifail':>5} | {'ovf':>3}"
        + "".join(f" | {s:>10}" for s in short)
    )
    print(hdr)
    print("-" * len(hdr))
    for e in sorted(entries, key=lambda x: -(x["gain_avg"] if x["gain_avg"] is not None else -999.0)):
        g_str = f"{e['gain_avg']:5.1f}" if e["gain_avg"] is not None else "    -"
        raw_str = f"{e['raw_avg']:8.1f}" if e["raw_avg"] is not None else "       -"
        sum_str = f"{e['rsrp_avg'] + e['gain_avg']:6.1f}" if e["gain_avg"] is not None else "     -"
        sinr_str = f"{e['sinr_avg']:5.1f}" if e["sinr_avg"] is not None else "    -"
        line = (
            f"{g_str} | {e['n']:4d} | {raw_str} | {e['rsrp_avg']:8.1f} | {sum_str} | "
            f"{sinr_str} | {e['regime']:<6} | {e['init_fail']:5d} | {e['ovf']:3d}"
        )
        for m in modes:
            rate = 100.0 * sum(int(r[f"ok_{m}"]) for r in e["rows"]) / e["n"]
            line += f" | {rate:9.2f}%"
        print(line)
    print()


def summarize_rows(label: str, rows, modes, ref: str, show_bins: bool = True):
    n = len(rows)
    if n == 0:
        print(f"=== {label}: 0 bursts ===")
        return
    rsrps = [int(r["rsrp_dBm"]) for r in rows]
    raws = [float(r["raw_rsrp_dB"]) for r in rows if r.get("raw_rsrp_dB")]
    sinrs = [float(r["sinr_dB"]) for r in rows if r.get("sinr_dB")]
    pcis = sorted({int(r["pci"]) for r in rows})
    ssbs = sorted({int(r["ssb_index"]) for r in rows})

    meta = f"Bursts: {n} | PCI: {pcis} | SSB idx: {ssbs} | rsrp_dBm: {min(rsrps)}/{sum(rsrps)/n:.1f}/{max(rsrps)}"
    if raws:
        meta += f" | raw_rsrp: {min(raws):.1f}/{sum(raws)/len(raws):.1f}/{max(raws):.1f} dB/RE"
    if sinrs:
        meta += f" | sinr: {min(sinrs):.1f}/{sum(sinrs)/len(sinrs):.1f}/{max(sinrs):.1f} dB"

    print(f"=== {label} ===")
    print(meta)
    print()

    ref = ref if ref in modes else modes[0]
    hdr_vs = f"vs {ref} (+/-)"
    print(f"{'CE Mode':<20} | {'Pass/Total':<11} | {'Rate(%)':>7} | {'ce_avg(us)':>10} | {'ce_p95(us)':>10} | {'ce_max(us)':>10} | {hdr_vs:<14} | {'McNemar p':>9}")
    print("-" * 111)
    for m in modes:
        oks = [int(r[f"ok_{m}"]) for r in rows]
        ref_oks = [int(r[f"ok_{ref}"]) for r in rows]
        lats = [float(r[f"ce_us_{m}"]) for r in rows]
        p_cnt = sum(oks)
        wins = sum(1 for a, b in zip(oks, ref_oks) if a == 1 and b == 0)
        losses = sum(1 for a, b in zip(oks, ref_oks) if a == 0 and b == 1)
        pval = mcnemar_exact_p(wins, losses)
        print(
            f"{m:<20} | {p_cnt:5d}/{n:<5d} | {100.0*p_cnt/n:6.2f}% | "
            f"{sum(lats)/n:10.2f} | {percentile(lats, 0.95):10.2f} | {max(lats):10.2f} | "
            f"+{wins}/-{losses:<9d} | {pval:9.3e}"
        )

    if show_bins:
        if len(sinrs) == n:
            bins = [
                ("<0 dB", lambda r: float(r["sinr_dB"]) < 0.0),
                ("0..5 dB", lambda r: 0.0 <= float(r["sinr_dB"]) < 5.0),
                ("5..10 dB", lambda r: 5.0 <= float(r["sinr_dB"]) < 10.0),
                (">=10 dB", lambda r: float(r["sinr_dB"]) >= 10.0),
            ]
            bin_title = "SINR-Binned Paired CRC Pass Rate:"
            col_name = "SINR Bin"
        else:
            bins = [
                ("<=-90 dBm", lambda r: int(r["rsrp_dBm"]) <= -90),
                ("-89..-85 dBm", lambda r: -89 <= int(r["rsrp_dBm"]) <= -85),
                ("-84..-80 dBm", lambda r: -84 <= int(r["rsrp_dBm"]) <= -80),
                (">=-79 dBm", lambda r: int(r["rsrp_dBm"]) >= -79),
            ]
            bin_title = "RSRP-Binned Paired CRC Pass Rate (legacy CSV without sinr_dB):"
            col_name = "RSRP Bin"

        print(f"\n{bin_title}")
        header = f"{col_name:<14} | {'N':>4}" + "".join(f" | {m[:10]:>10}" for m in modes)
        print(header)
        print("-" * len(header))
        for blabel, pred in bins:
            sub = [r for r in rows if pred(r)]
            if not sub:
                continue
            line = f"{blabel:<14} | {len(sub):4d}"
            for m in modes:
                rate = 100.0 * sum(int(r[f"ok_{m}"]) for r in sub) / len(sub)
                line += f" | {rate:9.2f}%"
            print(line)

    print("\nPaired Win/Loss Matrix (row pass & col fail):")
    short = [m[:9] for m in modes]
    mh = f"{'Row\\Col':<10}" + "".join(f" | {s:>9}" for s in short)
    print(mh)
    print("-" * len(mh))
    for m1, s1 in zip(modes, short):
        o1 = [int(r[f"ok_{m1}"]) for r in rows]
        row_str = f"{s1:<10}"
        for m2 in modes:
            o2 = [int(r[f"ok_{m2}"]) for r in rows]
            w = sum(1 for a, b in zip(o1, o2) if a == 1 and b == 0)
            row_str += f" | {w:9d}"
        print(row_str)
    print()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("csv_paths", nargs="+", help="One or more CSV files from OAI_PBCH_SHADOW_OUT")
    ap.add_argument("--ref", default="FIR", help="Reference mode name for McNemar test (default: FIR)")
    ap.add_argument("--per-file", action="store_true", help="Print per-file tables before combined summary")
    ap.add_argument("--regime", choices=["all", "linear", "floor"], default="all",
                    help="Filter bursts by gain linearity regime (default: all)")
    ap.add_argument("--floor-db", type=float, default=11.5,
                    help="raw_rsrp_dB threshold at/below which readings are flagged FLOOR-clamped (default: 11.5)")
    args = ap.parse_args()

    entries = []
    for path in args.csv_paths:
        e = load_csv(path, args.floor_db)
        if e is None:
            print(f"[SKIP] Missing or empty: {path}", file=sys.stderr)
            continue
        entries.append(e)

    if not entries:
        print("No bursts recorded across input CSV(s).")
        sys.exit(1)

    modes = entries[0]["modes"]
    if len(entries) > 1:
        print_linearity_table(entries, modes, args.floor_db)

    if args.regime == "linear":
        filtered = [e for e in entries if e["regime"] == "LINEAR"]
    elif args.regime == "floor":
        filtered = [e for e in entries if e["regime"] == "FLOOR"]
    else:
        filtered = entries

    if not filtered:
        print(f"No files matched regime={args.regime}.")
        sys.exit(1)

    if args.per_file or len(filtered) == 1:
        for e in filtered:
            summarize_rows(f"{e['name']} [{e['regime']}]", e["rows"], e["modes"], args.ref)

    if len(filtered) > 1:
        linear_rows = [r for e in filtered if e["regime"] == "LINEAR" for r in e["rows"]]
        floor_rows = [r for e in filtered if e["regime"] == "FLOOR" for r in e["rows"]]
        all_rows = [r for e in filtered for r in e["rows"]]

        if args.regime == "all" and linear_rows and floor_rows:
            summarize_rows(f"COMBINED LINEAR ONLY ({sum(1 for e in filtered if e['regime']=='LINEAR')} files)", linear_rows, modes, args.ref)
            summarize_rows(f"COMBINED FLOOR ONLY ({sum(1 for e in filtered if e['regime']=='FLOOR')} files)", floor_rows, modes, args.ref)
        summarize_rows(f"COMBINED {args.regime.upper()} ({len(filtered)} files)", all_rows, modes, args.ref)


if __name__ == "__main__":
    main()

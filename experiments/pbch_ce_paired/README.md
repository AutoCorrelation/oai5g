# Paired Live PBCH Channel Estimator Benchmark (`pbch_ce_paired`)

Reproducible, fair over-the-air (OTA) comparison framework for 5G NR SSB/PBCH channel estimators using OpenAirInterface5G (`nr-uesoftmodem`) and USRP B210.

Every received SSB burst (`rxdataF_pbch`) is copied non-blockingly into a background worker thread and decoded identically by all 7 estimators (`FIR`, `YeDNN`, `SP-SepMixer-v2-L1`, `SP-SepMixer-v2-L2`, `MLP-Mixer-L1`, `SpectralDelay-12x3`, `PhaseEquiv-Hybrid`). This eliminates beam-selection mismatch, time-varying fading drift, and unequal sample counts between runs.

## Directory Layout

```text
experiments/pbch_ce_paired/
├── README.md
├── run_paired_ota.sh              # Multi-gain live USRP B210 runner (--profile linear|stress|probe)
├── analyze_results.sh             # Wrapper around tools/scripts/summarize_pbch_shadow.py
└── results/
    ├── 20261224_lgu_3450mhz/      # LG U+ 3.450 GHz (PCI 960, SSB=4), 8 gains (56..40 dB)
    └── 20261224_lgu_lowgain_probe/ # Low-gain floor probe (38..10 dB)
```

## Harness Design (Gain Linearity & SINR Tracking)

Earlier measurements showed that on USRP B210 at LG U+ 3.450 GHz, OAI's `nr_ue_ssb_rsrp_measurements()` computes `ssb_rsrp_dBm = rsrp_db_per_re - rx_gain`. Once `rx_gain <= 46~48 dB`, `raw_rsrp_dB` clamps at the ADC/noise floor (`10~11 dB/RE`, `rsrp_dBm + rx_gain ≈ -35.2 dB`), causing printed `rsrp_dBm` to rise artificially as gain decreases.

To avoid mixing physically linear and floor-clamped regimes:
- `pbch_shadow_eval.c` logs `rx_gain_dB`, `raw_rsrp_dB` (via `nr_ue_calculate_ssb_rsrp`), `rsrp_dBm`, `sinr_dB`, and `cfo_hz` per burst, reports **SINR-binned** stats instead of `rsrp_dBm` bins, and tags each run as `LINEAR` or `FLOOR-CLAMPED` against `OAI_PBCH_SHADOW_FLOOR_DB` (default `11.5 dB/RE`).
- `summarize_pbch_shadow.py` prints a **Per-Gain Linearity & Pass-Rate Overview**, automatically splits **COMBINED LINEAR ONLY** vs **COMBINED FLOOR ONLY** vs **COMBINED ALL**, and stays backwards-compatible with legacy CSVs (inferring `rx_gain` from filename and `raw_rsrp_dB` / `init_fail` / `ovf` from sibling `.log`).
- `run_paired_ota.sh` provides gain sweep presets grounded in the B210 linearity curve, records `metadata.txt` (git rev, governor, params), and checks UHD availability before running.

## Quick Usage

```bash
# Default linear-RSRP stress sweep (58 56 54 52 50 48 dB)
./experiments/pbch_ce_paired/run_paired_ota.sh --profile linear --duration 30

# Cross from linear into ADC/noise floor (52 50 48 46 44 42 40 dB)
./experiments/pbch_ce_paired/run_paired_ota.sh --profile stress --duration 30

# Find the gain floor on a new antenna/location/cell
./experiments/pbch_ce_paired/run_paired_ota.sh --profile probe --duration 15

# Override gains explicitly
./experiments/pbch_ce_paired/run_paired_ota.sh --gains "56 52 48" --duration 30

# Re-analyze an existing results folder (supports --ref, --regime, --floor-db, --per-file)
./experiments/pbch_ce_paired/analyze_results.sh \
  experiments/pbch_ce_paired/results/20261224_lgu_3450mhz \
  --regime linear --ref PhaseEquiv-Hybrid
```

### Environment Variables (`pbch_shadow_eval.c`)
| Variable | Purpose |
| --- | --- |
| `OAI_PBCH_SHADOW_EVAL=1` | Enable non-blocking background paired evaluation |
| `OAI_PBCH_SHADOW_EVERY=N` | Periodic summary log interval (default: `50`) |
| `OAI_PBCH_SHADOW_FLOOR_DB=DB` | `raw_rsrp_dB` threshold for `FLOOR-CLAMPED` tag (default: `11.5`) |
| `OAI_PBCH_SHADOW_OUT=<csv>` | Per-burst CSV output path |
| `OAI_PBCH_CE_MODE=<mode>` | Active estimator used to maintain UE tracking lock |

### CSV Schema
```text
frame,slot,pci,ssb_index,rx_gain_dB,raw_rsrp_dB,rsrp_dBm,sinr_dB,cfo_hz,ok_<mode>,ce_us_<mode>,...
```

## 2026-12-24 Results (`results/20261224_lgu_3450mhz`)

- **Setup:** USRP B210 (`serial: 3218D08`), LG U+ 3.450 GHz (`-r 51 --numerology 1 --band 78 --ssb 210`), `PCI 960`, `SSB idx = 4`, CPU `powersave` governor
- **Integrity:** `0` UHD streaming overflows and `0` dropped shadow bursts across all 8 runs (`n = 8,540` identical bursts total)

### Per-Gain Linearity & Pass-Rate Overview (`floor threshold: raw_rsrp <= 11.5 dB/RE`)

| Gain | `N` | `raw_rsrp` | `rsrp_dBm` | `rsrp+g` | Regime | `ifail` | FIR | YeDNN | SP-v2-L1 | SP-v2-L2 | MLP-Mixer | SpecDelay-12x3 | PhaseEquiv-Hybrid |
| :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| 56 | 1012 | 18.0 | -83.7 | -27.7 | LINEAR | 0 | 55.04% | 98.62% | **99.11%** | 99.01% | 97.83% | 98.91% | **99.11%** |
| 52 | 1001 | 14.0 | -83.0 | -31.0 | LINEAR | 0 | 35.46% | 97.40% | 96.90% | 97.00% | 96.40% | 97.70% | **98.00%** |
| 50 | 1069 | 13.0 | -83.5 | -33.5 | LINEAR | 57 | 8.23% | 74.37% | 69.60% | 70.35% | 69.41% | 74.37% | **75.12%** |
| 48 | 505 | 11.0 | -83.0 | -35.0 | FLOOR | 143 | 2.97% | 74.26% | 68.32% | 69.70% | **76.83%** | 74.26% | 76.24% |
| 46 | 1126 | 10.0 | -81.4 | -35.4 | FLOOR | 52 | 1.87% | 64.30% | 50.09% | 51.78% | 63.41% | **64.39%** | 61.99% |
| 44 | 1175 | 10.0 | -79.2 | -35.2 | FLOOR | 11 | 1.53% | 65.79% | 53.36% | 56.51% | 66.38% | **66.89%** | 66.38% |
| 42 | 1253 | 11.0 | -77.0 | -35.0 | FLOOR | 0 | 2.47% | 77.89% | 70.95% | 71.75% | 79.73% | 78.21% | **80.45%** |
| 40 | 1399 | 11.0 | -74.9 | -34.9 | FLOOR | 15 | 3.72% | 79.41% | 77.63% | 78.48% | 80.99% | 79.63% | **81.56%** |

### Regime-Split Combined Summary

| Subset | `N` | FIR | YeDNN | SP-v2-L1 | SP-v2-L2 | MLP-Mixer | SpecDelay-12x3 | PhaseEquiv-Hybrid |
| --- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **LINEAR** (`56, 52, 50 dB`) | 3082 | 32.45% | 89.81% | 88.16% | 88.42% | 87.51% | **90.01%** | **90.43%** |
| **FLOOR** (`48..40 dB`) | 5458 | 2.51% | 72.54% | 64.33% | 65.88% | **73.54%** | 72.92% | **73.51%** |
| **ALL** (`56..40 dB`) | 8540 | 13.31% | 78.77% | 72.93% | 74.02% | 78.58% | **79.09%** | **79.61%** |

> In the `LINEAR` regime, `PhaseEquiv-Hybrid` (`90.43%`) significantly beats `FIR` (`p=0`), `MLP-Mixer-L1` (`p=2.827e-08`), `SP-SepMixer-v2-L1` (`p=1.129e-05`), and `SP-SepMixer-v2-L2` (`p=1.061e-04`). In the `FLOOR` regime, `SP-SepMixer-v2-L1/L2` drop ~7–8% behind `YeDNN`/`MLP-Mixer-L1`/`SpectralDelay-12x3`/`PhaseEquiv-Hybrid`.

### Background Latency (`n = 8,540`, `powersave` governor)

| CE Mode | `ce_avg` (µs) | `ce_p95` (µs) | `ce_max` (µs) |
| --- | :---: | :---: | :---: |
| `FIR` | 6.42 | 8.74 | 112.35 |
| `YeDNN` | 252.57 | 343.05 | 1031.92 |
| `SP-SepMixer-v2-L1` | 443.76 | 556.07 | 3844.14 |
| `SpectralDelay-12x3` | **512.21** | **641.30** | 1796.50 |
| `SP-SepMixer-v2-L2` | 546.65 | 664.55 | 1765.35 |
| `MLP-Mixer-L1` | 814.15 | 968.75 | 2723.13 |
| `PhaseEquiv-Hybrid` | 1613.10 | 1837.97 | 6017.70 |

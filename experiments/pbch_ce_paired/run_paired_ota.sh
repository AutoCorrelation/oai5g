#!/usr/bin/env bash
# SPDX-License-Identifier: CC-BY-4.0
# Reusable paired live USRP B210 PBCH channel estimator benchmark.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

BUILD_DIR="${REPO_ROOT}/build"
FREQ="3450000000"
PRB="51"
MU="1"
BAND="78"
SSB="210"
PROFILE="linear"
GAINS=""
DURATION="30"
TRACKER="phase_equiv_hybrid"
EVERY="250"
FLOOR_DB="11.5"
USRP_ARGS="type=b200"
REF_MODE="YeDNN"
OUT_DIR=""
CHECK_USRP=1

usage() {
  cat <<EOF
Usage: $(basename "$0") [options]

Presets (--profile):
  linear  58 56 54 52 50 48                (default: physically linear RSRP region)
  stress  52 50 48 46 44 42 40             (crosses from linear into ADC/noise floor)
  probe   56 52 48 44 40 36 32 28 24 20 16 12 8  (gain floor finder)

Options:
  --profile NAME         Gain sweep preset: linear|stress|probe (default: ${PROFILE})
  --gains "56 52 48"     Override preset with explicit space-separated gains (dB)
  --duration SEC         Seconds per gain point (default: ${DURATION})
  --tracker MODE         Active tracking CE mode (default: ${TRACKER})
  --freq HZ              DL center frequency in Hz (default: ${FREQ})
  --prb N                N_RB_DL (default: ${PRB})
  --mu N                 Numerology index (default: ${MU})
  --band N               3GPP band (default: ${BAND})
  --ssb SC               SSB start subcarrier offset (default: ${SSB})
  --every N              Periodic shadow report interval (default: ${EVERY})
  --floor-db DB          raw_rsrp_dB floor-clamp threshold (default: ${FLOOR_DB})
  --usrp-args ARGS       UHD device args (default: ${USRP_ARGS})
  --build-dir PATH       OAI build directory (default: ${BUILD_DIR})
  --out-dir PATH         Output directory (default: results/<timestamp>_<profile>)
  --ref MODE             Reference mode for McNemar summary (default: ${REF_MODE})
  --no-check             Skip uhd_find_devices preflight check
  -h, --help             Show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile)   PROFILE="$2"; shift 2 ;;
    --gains)     GAINS="$2"; shift 2 ;;
    --duration)  DURATION="$2"; shift 2 ;;
    --tracker)   TRACKER="$2"; shift 2 ;;
    --freq)      FREQ="$2"; shift 2 ;;
    --prb)       PRB="$2"; shift 2 ;;
    --mu)        MU="$2"; shift 2 ;;
    --band)      BAND="$2"; shift 2 ;;
    --ssb)       SSB="$2"; shift 2 ;;
    --every)     EVERY="$2"; shift 2 ;;
    --floor-db)  FLOOR_DB="$2"; shift 2 ;;
    --usrp-args) USRP_ARGS="$2"; shift 2 ;;
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    --out-dir)   OUT_DIR="$2"; shift 2 ;;
    --ref)       REF_MODE="$2"; shift 2 ;;
    --no-check)  CHECK_USRP=0; shift ;;
    -h|--help)   usage; exit 0 ;;
    *)           echo "[ERROR] Unknown option: $1" >&2; usage; exit 1 ;;
  esac
done

if [[ -z "${GAINS}" ]]; then
  case "${PROFILE}" in
    linear) GAINS="58 56 54 52 50 48" ;;
    stress) GAINS="52 50 48 46 44 42 40" ;;
    probe)  GAINS="56 52 48 44 40 36 32 28 24 20 16 12 8" ;;
    *)      echo "[ERROR] Unknown profile: ${PROFILE} (expected linear|stress|probe)" >&2; exit 1 ;;
  esac
fi

if [[ -z "${OUT_DIR}" ]]; then
  OUT_DIR="${SCRIPT_DIR}/results/$(date +%Y%m%d_%H%M%S)_${PROFILE}"
fi
mkdir -p "${OUT_DIR}"
OUT_DIR="$(cd "${OUT_DIR}" && pwd)"
BUILD_DIR="$(cd "${BUILD_DIR}" && pwd)"

if [[ ! -x "${BUILD_DIR}/nr-uesoftmodem" ]]; then
  echo "[ERROR] Missing ${BUILD_DIR}/nr-uesoftmodem. Build with: ninja -C ${BUILD_DIR} nr-uesoftmodem oai_usrpdevif" >&2
  exit 1
fi

if [[ "${CHECK_USRP}" -eq 1 ]] && command -v uhd_find_devices >/dev/null 2>&1; then
  if ! uhd_find_devices --args "${USRP_ARGS}" >/tmp/uhd_check_$$.log 2>&1; then
    echo "[ERROR] USRP device not found for --usrp-args '${USRP_ARGS}':" >&2
    cat /tmp/uhd_check_$$.log >&2
    rm -f /tmp/uhd_check_$$.log
    exit 2
  fi
  rm -f /tmp/uhd_check_$$.log
fi

GOV="$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || echo unknown)"
GIT_REV="$(git -C "${REPO_ROOT}" rev-parse --short HEAD 2>/dev/null || echo unknown)"

cat > "${OUT_DIR}/metadata.txt" <<EOF
timestamp=$(date -Iseconds)
git_rev=${GIT_REV}
profile=${PROFILE}
gains=${GAINS}
duration_sec=${DURATION}
tracker=${TRACKER}
freq_hz=${FREQ}
prb=${PRB}
mu=${MU}
band=${BAND}
ssb_sc=${SSB}
floor_db=${FLOOR_DB}
usrp_args=${USRP_ARGS}
cpu_governor=${GOV}
EOF

echo "========================================================================"
echo "Paired Live PBCH Shadow Eval"
echo "  Out dir   : ${OUT_DIR}"
echo "  Profile   : ${PROFILE} (gains: ${GAINS})"
echo "  Freq/PRB  : ${FREQ} Hz / ${PRB} PRB / mu=${MU} / band n${BAND} / ssb=${SSB}"
echo "  Duration  : ${DURATION}s per gain | floor_db=${FLOOR_DB} | gov=${GOV}"
echo "  Tracker   : ${TRACKER}"
echo "========================================================================"

for g in ${GAINS}; do
  csv="${OUT_DIR}/shadow_g${g}.csv"
  log="${OUT_DIR}/shadow_g${g}.log"
  echo ""
  echo ">>> Running gain=${g} dB for ${DURATION}s (tracker=${TRACKER}) ..."
  (
    cd "${BUILD_DIR}"
    LD_LIBRARY_PATH=. \
      OAI_PBCH_CE_MODE="${TRACKER}" \
      OAI_PBCH_SHADOW_EVAL=1 \
      OAI_PBCH_SHADOW_EVERY="${EVERY}" \
      OAI_PBCH_SHADOW_FLOOR_DB="${FLOOR_DB}" \
      OAI_PBCH_SHADOW_OUT="${csv}" \
      timeout -s INT "${DURATION}s" ./nr-uesoftmodem \
        -C "${FREQ}" -r "${PRB}" --numerology "${MU}" --band "${BAND}" \
        --ue-nb-ant-rx 1 --ue-nb-ant-tx 1 --ue-fo-compensation \
        --ssb "${SSB}" --non-stop --usrp-args "${USRP_ARGS}" --ue-rxgain "${g}" \
        > "${log}" 2>&1 || true
  )
  ovf="$(grep -v 'OBye\.' "${log}" | grep -ciE 'overflow|^O+$' || true)"
  ifail="$(grep -c 'synch Failed:' "${log}" || true)"
  raw_rsrp="$(grep -m1 -oE 'pbch rx ok\.\s*rsrp:-?[0-9]+ dB/RE' "${log}" || echo 'raw_rsrp: -')"
  echo "  ovf=${ovf} | init_fail=${ifail} | ${raw_rsrp} | csv=${csv}"
  grep -A 11 "PBCH shadow paired eval \[final\]" "${log}" || echo "  [WARN] No bursts locked at gain=${g} dB (see ${log})"
  sleep 1
done

echo ""
echo ">>> Generating combined analysis ..."
"${SCRIPT_DIR}/analyze_results.sh" "${OUT_DIR}" --ref "${REF_MODE}" --floor-db "${FLOOR_DB}" | tee "${OUT_DIR}/summary.txt"

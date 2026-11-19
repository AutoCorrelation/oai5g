#!/usr/bin/env bash
# SPDX-License-Identifier: CC-BY-4.0
# ==============================================================================
# dump_3carriers_40ms.sh: Capture 40ms 5G NR IQ dumps for LGU+, KT, and SKT
#                         using USRP B210 (30.72 Msps / FFT 1024).
# Usage:
#   ./tools/scripts/dump_3carriers_40ms.sh [GAIN] [ANT] [OUT_DIR]
# Example:
#   ./tools/scripts/dump_3carriers_40ms.sh 50 RX2 .
# ==============================================================================

set -euo pipefail

GAIN="${1:-50}"
ANT="${2:-RX2}"
OUT_DIR="${3:-.}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DUMP_PY="${SCRIPT_DIR}/dump_usrp_40ms.py"

mkdir -p "${OUT_DIR}"

declare -a CARRIERS=(
  "lgu:3450000000"
  "kt:3547500000"
  "skt:3655200000"
)

for entry in "${CARRIERS[@]}"; do
  name="${entry%%:*}"
  freq="${entry##*:}"
  out_file="${OUT_DIR}/${name}_40ms.dat"
  echo "======================================================================"
  echo " Capturing ${name^^}: Freq=${freq} Hz, Gain=${GAIN} dB, Ant=${ANT}, Out=${out_file}"
  echo "======================================================================"
  python3 "${DUMP_PY}" -C "${freq}" -o "${out_file}" --ant "${ANT}" --full-rate -g "${GAIN}"
done

echo "All 3 carrier dumps saved in ${OUT_DIR}."

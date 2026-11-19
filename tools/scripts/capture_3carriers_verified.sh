#!/usr/bin/env bash
# SPDX-License-Identifier: CC-BY-4.0
# ==============================================================================
# capture_3carriers_verified.sh:
#   One-command wrapper for verified 3-carrier (LGU+, KT, SKT) 40ms IQ dumps
#   using nr-uesoftmodem SSB verification + USRP B210 (30.72 Msps / 51 PRB).
#
# Usage:
#   ./tools/scripts/capture_3carriers_verified.sh [OUT_DIR] [EXTRA_ARGS...]
# Examples:
#   ./tools/scripts/capture_3carriers_verified.sh ./field_dump_01
#   ./tools/scripts/capture_3carriers_verified.sh ./field_dump_01 --dump-gain 50 --modem-rxgain 110
#   ./tools/scripts/capture_3carriers_verified.sh ./field_dump_01 --carriers lgu,skt
# ==============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PY_SCRIPT="${SCRIPT_DIR}/capture_3carriers_verified.py"

OUT_DIR="${1:-./dumps_3carriers_$(date +%Y%m%d_%H%M%S)}"
if [[ $# -ge 1 ]]; then
  shift
fi

SUDO_FLAG=()
if [[ "${EUID}" -ne 0 ]]; then
  SUDO_FLAG=(--use-sudo)
fi

exec python3 "${PY_SCRIPT}" -o "${OUT_DIR}" "${SUDO_FLAG[@]}" "$@"

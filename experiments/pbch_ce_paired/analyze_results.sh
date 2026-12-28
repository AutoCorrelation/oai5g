#!/usr/bin/env bash
# SPDX-License-Identifier: CC-BY-4.0
# Analyze all shadow_g*.csv files inside a results directory (with linearity split & McNemar tests).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

if [[ $# -lt 1 ]]; then
  echo "Usage: $(basename "$0") <results_dir> [--ref MODE] [--regime all|linear|floor] [--floor-db DB] [--per-file]" >&2
  exit 1
fi

RES_DIR="$1"
shift

mapfile -t CSVS < <(ls -1v "${RES_DIR}"/shadow_g*.csv 2>/dev/null || true)
if [[ ${#CSVS[@]} -eq 0 ]]; then
  echo "[ERROR] No shadow_g*.csv found in ${RES_DIR}" >&2
  exit 1
fi

python3 "${REPO_ROOT}/tools/scripts/summarize_pbch_shadow.py" --per-file "$@" "${CSVS[@]}"

#!/usr/bin/env bash
# SPDX-License-Identifier: CC-BY-4.0
# ==============================================================================
# OpenAirInterface 5G NR-UE KT Band n78 Frequency Candidate Sweeper Wrapper
# ==============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PYTHON_SCRIPT="${SCRIPT_DIR}/scan_kt_frequencies.py"

if [[ ! -f "${PYTHON_SCRIPT}" ]]; then
    echo "Error: Python scanner script not found at ${PYTHON_SCRIPT}"
    exit 1
fi

chmod +x "${PYTHON_SCRIPT}"

echo "======================================================================"
echo " Starting KT 5G NR Band n78 20-Candidate Automated Sweep"
echo " Target Band: 3500.000 MHz ~ 3600.000 MHz (20 Points, 5 MHz Step)"
echo "======================================================================"

exec python3 "${PYTHON_SCRIPT}" "$@"

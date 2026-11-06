#!/usr/bin/env bash
# SPDX-License-Identifier: CC-BY-4.0
# ==============================================================================
# OpenAirInterface 5G NR-UE USRP B210 PBCH CRC Check Evaluation Runner
# ==============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

PYTHON_SCRIPT="${SCRIPT_DIR}/run_usrp_pbch_eval.py"

if [[ ! -f "${PYTHON_SCRIPT}" ]]; then
    echo "Error: Python evaluation script not found at ${PYTHON_SCRIPT}"
    exit 1
fi

exec python3 "${PYTHON_SCRIPT}" "$@"

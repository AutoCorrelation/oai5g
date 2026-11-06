#!/bin/bash
# SPDX-License-Identifier: CC-BY-4.0
# ==============================================================================
# dump_usrp_40ms.sh: Capture 40ms 5G NR IQ dump using USRP B210
# Usage:
#   ./dump_usrp_40ms.sh [FREQ] [OUTPUT] [GAIN] [EXTRA_ARGS]
# Example (FFT 1024 Full Rate):
#   ./dump_usrp_40ms.sh 3650000000 dump_1024_40ms.dat 64 --full-rate
# ==============================================================================

FREQ=${1:-3650000000}
OUTPUT=${2:-"dump_40ms.dat"}
GAIN=${3:-64}
shift 3 2>/dev/null || shift $#

echo "======================================================================"
echo " Starting 40ms IQ Dump: Freq=${FREQ}Hz, Gain=${GAIN}dB, Output=${OUTPUT}"
echo " Extra args: $@"
echo "======================================================================"

python3 tools/scripts/dump_usrp_40ms.py -C ${FREQ} -g ${GAIN} -o ${OUTPUT} "$@"

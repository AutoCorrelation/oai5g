#!/usr/bin/env bash
# SPDX-License-Identifier: CC-BY-4.0
# ==============================================================================
# OpenAirInterface 5G NR-UE Downlink Synchronization Execution & Analyzer Script
# 
# Purpose:
#   Simulates and verifies the NR-UE Downlink Synchronization pipeline
#   (PSS detection, CFO estimation/compensation, SSS detection, Cell ID resolution,
#   PBCH DMRS correlation, and Polar decoding/MIB extraction) using nr_pbchsim.
#
# Usage:
#   ./tools/scripts/run_dl_sync_sim.sh [OPTIONS]
#
# Options:
#   -r, --prb <num>        Number of DL PRBs (default: 106)
#   -m, --numerology <idx> Numerology index: 0 (15kHz) or 1 (30kHz) (default: 1)
#   -s, --snr <dB>         Starting SNR in dB (default: 15)
#   -S, --end-snr <dB>     Ending SNR in dB (optional sweep from -s to -S)
#   -o, --cfo <Hz>         Carrier Frequency Offset in Hz (default: 0)
#   -n, --frames <num>     Number of frames/trials (default: 10)
#   -N, --cell-id <id>     Physical Cell ID (default: 0)
#   -g, --channel <model>  Channel model: A,B,C,D (SCM) or E,F,G (EPA,EVA,ETU)
#   -b, --build-only       Only build the simulation targets and exit
#   --rebuild              Force cmake re-configuration and rebuild
#   -h, --help             Show this help message
# ==============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
BUILD_DIR="${REPO_ROOT}/build"

# Default parameters
PRB=106
NUMEROLOGY=1
SNR=15
END_SNR=""
CFO=0
FRAMES=10
CELL_ID=0
CHANNEL=""
BUILD_ONLY=false
FORCE_REBUILD=false

print_banner() {
    cat << "EOF"
========================================================================
     _   _ ____        _   _ _____   ____             ____  _           
    | \ | |  _ \      | | | | ____| / ___| _   _ _ __ / ___|(_)_ __ ___  
    |  \| | |_) |_____| | | |  _|   \___ \| | | | '_ \\___ \| | '_ ` _ \ 
    | |\  |  _ <|_____| |_| | |___   ___) | |_| | | | |___) | | | | | | |
    |_| \_|_| \_\      \___/|_____| |____/ \__, |_| |_|____/|_|_| |_| |_|
                                           |___/                         
       OAI 5G NR Downlink Synchronization Analyzer & Simulator
========================================================================
EOF
}

usage() {
    print_banner
    echo "Usage: $0 [OPTIONS]"
    echo ""
    echo "Options:"
    echo "  -r, --prb <num>        Number of DL PRBs (default: 106)"
    echo "  -m, --numerology <idx> Numerology index: 0=15kHz, 1=30kHz (default: 1)"
    echo "  -s, --snr <dB>         Starting SNR in dB (default: 15)"
    echo "  -S, --end-snr <dB>     Ending SNR in dB (optional sweep from -s to -S)"
    echo "  -o, --cfo <Hz>         Carrier Frequency Offset in Hz (default: 0)"
    echo "  -n, --frames <num>     Number of frames/trials (default: 10)"
    echo "  -N, --cell-id <id>     Physical Cell ID (default: 0)"
    echo "  -g, --channel <model>  Channel model: A,B,C,D (SCM) or E,F,G (EPA,EVA,ETU)"
    echo "  -b, --build-only       Build the simulation binaries and exit"
    echo "  --rebuild              Force re-configuration and re-build"
    echo "  -h, --help             Show this help message"
    echo ""
    echo "Example Scenarios:"
    echo "  1. Quick nominal test (106 PRB @ 30kHz, SNR 15dB):"
    echo "     $0 -n 10 -s 15"
    echo ""
    echo "  2. Frequency offset resilience test (CFO = +2000 Hz):"
    echo "     $0 -n 20 -s 15 -o 2000"
    echo ""
    echo "  3. SNR sensitivity sweep (0 dB to 15 dB):"
    echo "     $0 -n 100 -s 0 -S 15"
    echo ""
    exit 0
}

# Parse command line options
while [[ $# -gt 0 ]]; do
    case "$1" in
        -r|--prb)
            PRB="$2"
            shift 2
            ;;
        -m|--numerology)
            NUMEROLOGY="$2"
            shift 2
            ;;
        -s|--snr)
            SNR="$2"
            shift 2
            ;;
        -S|--end-snr)
            END_SNR="$2"
            shift 2
            ;;
        -o|--cfo)
            CFO="$2"
            shift 2
            ;;
        -n|--frames)
            FRAMES="$2"
            shift 2
            ;;
        -N|--cell-id)
            CELL_ID="$2"
            shift 2
            ;;
        -g|--channel)
            CHANNEL="$2"
            shift 2
            ;;
        -b|--build-only)
            BUILD_ONLY=true
            shift
            ;;
        --rebuild)
            FORCE_REBUILD=true
            shift
            ;;
        -h|--help)
            usage
            ;;
        *)
            echo "Unknown option: $1"
            usage
            ;;
    esac
done

ensure_build() {
    echo "[1/3] Checking build environment..."
    if [[ ! -d "${BUILD_DIR}" ]] || [[ "${FORCE_REBUILD}" == "true" ]]; then
        echo "Creating build directory and configuring CMake with -DENABLE_PHYSIM_TESTS=ON..."
        mkdir -p "${BUILD_DIR}"
        cd "${BUILD_DIR}"
        cmake .. -GNinja -DENABLE_PHYSIM_TESTS=ON
    fi

    cd "${BUILD_DIR}"
    if [[ ! -f "${BUILD_DIR}/nr_pbchsim" ]] || [[ ! -f "${BUILD_DIR}/libldpc.so" ]] || [[ "${FORCE_REBUILD}" == "true" ]]; then
        echo "Building simulation targets (nr_pbchsim, ldpc, ldpc_orig)..."
        ninja nr_pbchsim ldpc ldpc_orig
    else
        echo "Target nr_pbchsim and libraries are up to date."
    fi
}

run_simulation() {
    echo "[2/3] Preparing simulation parameters:"
    echo "  - DL Bandwidth     : ${PRB} PRBs"
    echo "  - Numerology       : ${NUMEROLOGY} ($( [[ ${NUMEROLOGY} -eq 1 ]] && echo '30 kHz SCS' || echo '15 kHz SCS' ))"
    echo "  - Physical Cell ID : ${CELL_ID}"
    echo "  - Starting SNR     : ${SNR} dB $( [[ -n "${END_SNR}" ]] && echo "-> ${END_SNR} dB" )"
    echo "  - Carrier Offset   : ${CFO} Hz"
    echo "  - Test Frames      : ${FRAMES}"
    if [[ -n "${CHANNEL}" ]]; then
        echo "  - Channel Model    : ${CHANNEL}"
    else
        echo "  - Channel Model    : AWGN"
    fi
    echo ""

    echo "[3/3] Executing Downlink Synchronization Pipeline (nr_initial_sync)..."
    cd "${BUILD_DIR}"

    CMD=("./nr_pbchsim" "-I" "-R" "${PRB}" "-m" "${NUMEROLOGY}" "-n" "${FRAMES}" "-s" "${SNR}" "-N" "${CELL_ID}")

    if [[ -n "${END_SNR}" ]]; then
        CMD+=("-S" "${END_SNR}")
    fi

    if [[ "${CFO}" -ne 0 ]]; then
        CMD+=("-o" "${CFO}")
    fi

    if [[ -n "${CHANNEL}" ]]; then
        CMD+=("-g" "${CHANNEL}")
    fi

    echo "Command: ${CMD[*]}"
    echo "------------------------------------------------------------------------"
    "${CMD[@]}"
    echo "------------------------------------------------------------------------"
    echo "Simulation completed successfully."
}

# Main entrypoint
print_banner
ensure_build

if [[ "${BUILD_ONLY}" == "true" ]]; then
    echo "Build completed (--build-only specified). Exiting."
    exit 0
fi

run_simulation

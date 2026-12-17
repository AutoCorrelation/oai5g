#!/usr/bin/env bash
# Pin OAI softmodem/physim execution to Intel P-cores (default: 0-15 on i9-12900KS)
# and optionally elevate scheduling to SCHED_FIFO.

set -euo pipefail

CORES="0-15"
RT_PRIO=""

usage() {
  cat <<'EOF'
Usage: run_oai_pcore.sh [--cores <cpulist>] [--rt [prio]] [--] <command> [args...]

Options:
  --cores <cpulist>  CPU list to pin via taskset (default: 0-15, P-cores on i9-12900KS)
  --rt [prio]        Run with SCHED_FIFO via chrt -f <prio> (default prio: 80; needs root/CAP_SYS_NICE)
  -h, --help         Show this help message

Examples:
  ./tools/scripts/run_oai_pcore.sh ./build_release/nr_pbchsim -n 100
  sudo ./tools/scripts/run_oai_pcore.sh --rt 80 ./build_release/nr-uesoftmodem -O <conf> --usrp-args "type=b200"
  sudo ./tools/scripts/run_oai_pcore.sh --cores 0-15 --rt ./build_release/nr-softmodem -O <conf>
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --cores)
      [[ $# -ge 2 ]] || { echo "Error: --cores requires an argument" >&2; exit 1; }
      CORES="$2"
      shift 2
      ;;
    --cores=*)
      CORES="${1#*=}"
      shift
      ;;
    --rt)
      if [[ $# -ge 2 && "$2" =~ ^[0-9]+$ ]]; then
        RT_PRIO="$2"
        shift 2
      else
        RT_PRIO="80"
        shift
      fi
      ;;
    --rt=*)
      RT_PRIO="${1#*=}"
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    --)
      shift
      break
      ;;
    -*)
      echo "Error: unknown option '$1'" >&2
      usage
      exit 1
      ;;
    *)
      break
      ;;
  esac
done

if [[ $# -eq 0 ]]; then
  usage
  exit 1
fi

if [[ -n "$RT_PRIO" ]]; then
  exec taskset -c "$CORES" chrt -f "$RT_PRIO" "$@"
else
  exec taskset -c "$CORES" "$@"
fi

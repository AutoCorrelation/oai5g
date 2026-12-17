#!/usr/bin/env bash
# On-demand runtime performance tuning for OAI 5G + USRP B210 (non-persistent).
# Usage:
#   sudo ./tools/scripts/oai_perf_tune.sh apply
#   sudo ./tools/scripts/oai_perf_tune.sh revert
#        ./tools/scripts/oai_perf_tune.sh status

set -euo pipefail

STATE_FILE="/run/oai_perf_tune.state"

usage() {
  cat <<'EOF'
Usage: oai_perf_tune.sh <apply|revert|status>

Commands:
  apply   Apply non-persistent performance tuning (requires root/sudo):
            - CPU governor -> performance, EPP -> performance (all cores)
            - Disable CPU idle C-states above POLL (cpupower idle-set -D 1)
            - USB: usbfs_memory_mb=1000, disable usbcore & USRP autosuspend
            - Sysctl: rmem/wmem=134217728, netdev_max_backlog=250000,
                      vm.swappiness=10, kernel.sched_rt_runtime_us=-1
  revert  Restore saved pre-apply settings (or Linux defaults if no snapshot)
  status  Show current CPU, C-state, USB, and sysctl tuning values
EOF
}

require_root() {
  if [[ ${EUID} -ne 0 ]]; then
    echo "Error: '$1' requires root privileges. Run with: sudo $0 $1" >&2
    exit 1
  fi
}

require_cmd() {
  if ! command -v "$1" >/dev/null 2>&1; then
    echo "Error: required command '$1' not found in PATH." >&2
    exit 1
  fi
}

find_usrp_usb_chain() {
  local d parent devname
  declare -A seen=()
  for d in /sys/bus/usb/devices/*; do
    [[ -f "$d/idVendor" ]] || continue
    if [[ "$(<"$d/idVendor")" == "2500" ]]; then
      local cur
      cur="$(readlink -f "$d")"
      while [[ -n "$cur" && "$cur" != "/sys/devices" && "$cur" != "/" ]]; do
        devname="$(basename "$cur")"
        if [[ -f "$cur/power/control" && "$devname" =~ ^[0-9]+-[0-9.]+$ ]]; then
          if [[ -z "${seen[$cur]:-}" ]]; then
            seen["$cur"]=1
            echo "$cur"
          fi
        else
          break
        fi
        parent="$(dirname "$cur")"
        [[ "$parent" == "$cur" ]] && break
        cur="$parent"
      done
    fi
  done
  return 0
}

save_initial_state() {
  if [[ -f "$STATE_FILE" ]]; then
    echo "[info] Existing snapshot found at $STATE_FILE; keeping original pre-tuning values."
    return 0
  fi

  local orig_gov orig_epp orig_usbfs orig_usb_auto
  orig_gov="$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || echo powersave)"
  orig_epp="$(cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference 2>/dev/null || echo balance_performance)"
  orig_usbfs="$(cat /sys/module/usbcore/parameters/usbfs_memory_mb 2>/dev/null || echo 16)"
  orig_usb_auto="$(cat /sys/module/usbcore/parameters/autosuspend 2>/dev/null || echo 2)"

  local orig_rmem_max orig_wmem_max orig_rmem_def orig_wmem_def orig_backlog orig_swap orig_rt
  orig_rmem_max="$(sysctl -n net.core.rmem_max)"
  orig_wmem_max="$(sysctl -n net.core.wmem_max)"
  orig_rmem_def="$(sysctl -n net.core.rmem_default)"
  orig_wmem_def="$(sysctl -n net.core.wmem_default)"
  orig_backlog="$(sysctl -n net.core.netdev_max_backlog)"
  orig_swap="$(sysctl -n vm.swappiness)"
  orig_rt="$(sysctl -n kernel.sched_rt_runtime_us)"

  local -a usb_entries=()
  local u ctrl auto delay
  while IFS= read -r u; do
    [[ -n "$u" ]] || continue
    ctrl="$(cat "$u/power/control" 2>/dev/null || echo auto)"
    auto="$(cat "$u/power/autosuspend" 2>/dev/null || echo "")"
    delay="$(cat "$u/power/autosuspend_delay_ms" 2>/dev/null || echo "")"
    usb_entries+=("${u}|${ctrl}|${auto}|${delay}")
  done < <(find_usrp_usb_chain)

  {
    printf 'ORIG_GOVERNOR=%q\n' "$orig_gov"
    printf 'ORIG_EPP=%q\n' "$orig_epp"
    printf 'ORIG_USBFS_MB=%q\n' "$orig_usbfs"
    printf 'ORIG_USB_AUTOSUSPEND=%q\n' "$orig_usb_auto"
    printf 'ORIG_RMEM_MAX=%q\n' "$orig_rmem_max"
    printf 'ORIG_WMEM_MAX=%q\n' "$orig_wmem_max"
    printf 'ORIG_RMEM_DEFAULT=%q\n' "$orig_rmem_def"
    printf 'ORIG_WMEM_DEFAULT=%q\n' "$orig_wmem_def"
    printf 'ORIG_NETDEV_BACKLOG=%q\n' "$orig_backlog"
    printf 'ORIG_SWAPPINESS=%q\n' "$orig_swap"
    printf 'ORIG_RT_RUNTIME=%q\n' "$orig_rt"
    printf 'USB_ENTRIES=('
    for entry in "${usb_entries[@]}"; do
      printf '%q ' "$entry"
    done
    printf ')\n'
  } > "$STATE_FILE"

  echo "[info] Saved pre-tuning snapshot to $STATE_FILE"
}

write_sysfs_if_exists() {
  local path="$1"
  local val="$2"
  if [[ -w "$path" ]]; then
    printf '%s' "$val" > "$path"
  fi
}

apply_tuning() {
  require_root "apply"
  require_cmd cpupower
  require_cmd sysctl

  save_initial_state

  echo "[1/4] Setting CPU governor to 'performance' and EPP to 'performance'..."
  cpupower frequency-set -g performance >/dev/null
  local f
  for f in /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference; do
    write_sysfs_if_exists "$f" "performance"
  done

  echo "[2/4] Disabling CPU C-states above POLL (cpupower idle-set -D 1)..."
  cpupower idle-set -D 1 >/dev/null

  echo "[3/4] Tuning USB buffer (usbfs_memory_mb=1000) and disabling USB autosuspend..."
  write_sysfs_if_exists /sys/module/usbcore/parameters/usbfs_memory_mb 1000
  write_sysfs_if_exists /sys/module/usbcore/parameters/autosuspend -1

  local u
  while IFS= read -r u; do
    [[ -n "$u" ]] || continue
    write_sysfs_if_exists "$u/power/control" "on"
    write_sysfs_if_exists "$u/power/autosuspend" "-1"
    write_sysfs_if_exists "$u/power/autosuspend_delay_ms" "-1"
  done < <(find_usrp_usb_chain)

  echo "[4/4] Tuning network socket buffers and kernel latency parameters..."
  sysctl -q -w \
    net.core.rmem_max=134217728 \
    net.core.wmem_max=134217728 \
    net.core.rmem_default=134217728 \
    net.core.wmem_default=134217728 \
    net.core.netdev_max_backlog=250000 \
    vm.swappiness=10 \
    kernel.sched_rt_runtime_us=-1

  echo "[done] Performance tuning applied (non-persistent)."
  show_status
}

revert_tuning() {
  require_root "revert"
  require_cmd cpupower
  require_cmd sysctl

  local ORIG_GOVERNOR="powersave"
  local ORIG_EPP="balance_performance"
  local ORIG_USBFS_MB="16"
  local ORIG_USB_AUTOSUSPEND="2"
  local ORIG_RMEM_MAX="4194304"
  local ORIG_WMEM_MAX="4194304"
  local ORIG_RMEM_DEFAULT="212992"
  local ORIG_WMEM_DEFAULT="212992"
  local ORIG_NETDEV_BACKLOG="1000"
  local ORIG_SWAPPINESS="60"
  local ORIG_RT_RUNTIME="950000"
  local -a USB_ENTRIES=()

  if [[ -f "$STATE_FILE" ]]; then
    # shellcheck disable=SC1090
    source "$STATE_FILE"
    echo "[info] Loaded saved snapshot from $STATE_FILE"
  else
    echo "[warn] No snapshot at $STATE_FILE; restoring standard system defaults."
  fi

  echo "[1/4] Re-enabling CPU C-states (cpupower idle-set -E)..."
  cpupower idle-set -E >/dev/null

  echo "[2/4] Restoring CPU governor ('$ORIG_GOVERNOR') and EPP ('$ORIG_EPP')..."
  cpupower frequency-set -g "$ORIG_GOVERNOR" >/dev/null
  local f
  for f in /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference; do
    write_sysfs_if_exists "$f" "$ORIG_EPP"
  done

  echo "[3/4] Restoring USB buffer and autosuspend parameters..."
  write_sysfs_if_exists /sys/module/usbcore/parameters/usbfs_memory_mb "$ORIG_USBFS_MB"
  write_sysfs_if_exists /sys/module/usbcore/parameters/autosuspend "$ORIG_USB_AUTOSUSPEND"

  local entry u ctrl auto delay
  for entry in "${USB_ENTRIES[@]}"; do
    IFS='|' read -r u ctrl auto delay <<< "$entry"
    [[ -d "$u" ]] || continue
    [[ -n "$ctrl" ]] && write_sysfs_if_exists "$u/power/control" "$ctrl"
    [[ -n "$auto" ]] && write_sysfs_if_exists "$u/power/autosuspend" "$auto"
    [[ -n "$delay" ]] && write_sysfs_if_exists "$u/power/autosuspend_delay_ms" "$delay"
  done

  echo "[4/4] Restoring sysctl network/kernel parameters..."
  sysctl -q -w \
    "net.core.rmem_max=${ORIG_RMEM_MAX}" \
    "net.core.wmem_max=${ORIG_WMEM_MAX}" \
    "net.core.rmem_default=${ORIG_RMEM_DEFAULT}" \
    "net.core.wmem_default=${ORIG_WMEM_DEFAULT}" \
    "net.core.netdev_max_backlog=${ORIG_NETDEV_BACKLOG}" \
    "vm.swappiness=${ORIG_SWAPPINESS}" \
    "kernel.sched_rt_runtime_us=${ORIG_RT_RUNTIME}"

  rm -f "$STATE_FILE"
  echo "[done] System parameters reverted."
  show_status
}

show_status() {
  local drv govs epps
  drv="$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_driver 2>/dev/null || echo unknown)"
  govs="$(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor 2>/dev/null | sort -u | tr '\n' ' ' | sed 's/ $//')"
  epps="$(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference 2>/dev/null | sort -u | tr '\n' ' ' | sed 's/ $//')"

  echo "=== OAI Performance Tuning Status ==="
  if [[ -f "$STATE_FILE" ]]; then
    echo "Snapshot active         : yes ($STATE_FILE)"
  else
    echo "Snapshot active         : no"
  fi
  echo "CPU scaling driver      : $drv"
  echo "CPU governor (unique)   : ${govs:-unknown}"
  echo "CPU EPP (unique)        : ${epps:-n/a}"

  if [[ -d /sys/devices/system/cpu/cpu0/cpuidle ]]; then
    local s name dis total_cstates disabled_cstates
    echo -n "CPU0 idle states        :"
    for s in /sys/devices/system/cpu/cpu0/cpuidle/state*; do
      [[ -d "$s" ]] || continue
      name="$(cat "$s/name" 2>/dev/null || basename "$s")"
      dis="$(cat "$s/disable" 2>/dev/null || echo "?")"
      echo -n " ${name}(disable=${dis})"
    done
    echo
    total_cstates=$(find /sys/devices/system/cpu/cpu*/cpuidle/state* -maxdepth 0 2>/dev/null | wc -l)
    disabled_cstates=$(awk '$1 == "1" { c++ } END { print c + 0 }' /sys/devices/system/cpu/cpu*/cpuidle/state*/disable 2>/dev/null)
    echo "All CPUs idle disabled  : ${disabled_cstates}/${total_cstates} state entries disabled"
  fi

  echo "usbfs_memory_mb         : $(cat /sys/module/usbcore/parameters/usbfs_memory_mb 2>/dev/null || echo n/a)"
  echo "usbcore.autosuspend     : $(cat /sys/module/usbcore/parameters/autosuspend 2>/dev/null || echo n/a)"

  local u
  while IFS= read -r u; do
    [[ -n "$u" ]] || continue
    echo "USRP USB chain          : $(basename "$u") speed=$(cat "$u/speed" 2>/dev/null || echo ?)M control=$(cat "$u/power/control" 2>/dev/null || echo ?) autosuspend=$(cat "$u/power/autosuspend" 2>/dev/null || echo ?) delay_ms=$(cat "$u/power/autosuspend_delay_ms" 2>/dev/null || echo ?)"
  done < <(find_usrp_usb_chain)

  echo "net.core.rmem_max       : $(sysctl -n net.core.rmem_max)"
  echo "net.core.wmem_max       : $(sysctl -n net.core.wmem_max)"
  echo "net.core.rmem_default   : $(sysctl -n net.core.rmem_default)"
  echo "net.core.wmem_default   : $(sysctl -n net.core.wmem_default)"
  echo "net.core.netdev_backlog : $(sysctl -n net.core.netdev_max_backlog)"
  echo "vm.swappiness           : $(sysctl -n vm.swappiness)"
  echo "sched_rt_runtime_us     : $(sysctl -n kernel.sched_rt_runtime_us)"
}

case "${1:-}" in
  apply)
    apply_tuning
    ;;
  revert)
    revert_tuning
    ;;
  status)
    show_status
    ;;
  -h|--help|help|"")
    usage
    [[ -n "${1:-}" ]] && exit 0 || exit 1
    ;;
  *)
    echo "Error: unknown command '$1'" >&2
    usage
    exit 1
    ;;
esac

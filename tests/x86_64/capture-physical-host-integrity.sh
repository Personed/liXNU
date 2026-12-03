#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Capture private before/after Linux host evidence for physical hosted-XNU runs.
set -euo pipefail

usage() {
  echo "usage: $0 {before|after} PRIVATE_BUNDLE_DIR" >&2
  exit 2
}

if (( $# != 2 )); then
  usage
fi

phase=$1
case "$phase" in
  before|after) ;;
  *) usage ;;
esac

for required in awk cat date diff dirname find mkdir mktemp mv ps realpath rm sha256sum sort stat tr uname xargs; do
  if ! command -v "$required" >/dev/null 2>&1; then
    echo "required command is missing: $required" >&2
    exit 1
  fi
done

if ! realpath -m -- . >/dev/null 2>&1 ||
   ! stat -c '%a' . >/dev/null 2>&1 ||
   ! sort -z </dev/null >/dev/null 2>&1 ||
   ! LC_ALL=C mv --help 2>&1 | awk '/--no-target-directory/ { found = 1 } END { exit !found }'; then
  echo "this collector requires GNU-compatible realpath -m, stat -c, sort -z, and mv -T" >&2
  exit 1
fi

if [[ $(uname -s) != Linux || $(uname -m) != x86_64 ]]; then
  echo "this collector requires an x86_64 Linux host" >&2
  exit 1
fi
if (( EUID != 0 )); then
  echo "run this collector with sudo so kernel logs and module state are captured" >&2
  exit 1
fi

script_path=$(realpath -- "$BASH_SOURCE")
script_dir=$(cd -- "$(dirname -- "$script_path")" && pwd -P)
repo_root=$(cd -- "$script_dir/../.." && pwd -P)
bundle_dir=$(realpath -m -- "$2")
case "$bundle_dir/" in
  "$repo_root/"*)
    echo "evidence bundles must be outside the repository" >&2
    exit 2
    ;;
esac
bundle_path=$bundle_dir

umask 077
mkdir -m 700 -p -- "$bundle_dir"
cd -- "$bundle_dir"
bundle_actual_path=$(pwd -P)
if [[ $bundle_actual_path != "$bundle_path" ]]; then
  echo "bundle path changed during setup; choose a fresh private path" >&2
  exit 2
fi
bundle_owner=$(stat -c '%u' .)
if [[ $bundle_owner != 0 ]]; then
  echo "bundle directory must be root-owned; choose a path that does not already exist" >&2
  exit 2
fi
bundle_mode=$(stat -c '%a' .)
if (( (8#$bundle_mode & 077) != 0 )); then
  echo "bundle directory must not be accessible by group or other users" >&2
  exit 2
fi
bundle_dir=.

mktemp_probe=
cleanup_mktemp_probe() {
  if [[ -n $mktemp_probe ]]; then
    rm -f -- "$mktemp_probe"
  fi
}
trap cleanup_mktemp_probe EXIT
if ! mktemp_probe=$(mktemp -- "$bundle_dir/.mktemp-preflight.XXXXXX"); then
  echo "mktemp does not support the private bundle template syntax" >&2
  exit 1
fi
if [[ ! -f $mktemp_probe || -L $mktemp_probe ]]; then
  echo "mktemp did not create a regular private probe file" >&2
  exit 1
fi
rm -f -- "$mktemp_probe"
mktemp_probe=
trap - EXIT

if [[ $phase == before ]]; then
  if [[ -n $(find "$bundle_dir" -mindepth 1 -maxdepth 1 -print -quit) ]]; then
    echo "before capture requires an empty bundle directory" >&2
    exit 2
  fi
else
  for existing in "$bundle_dir/after" "$bundle_dir/comparison" "$bundle_dir/manifest.sha256"; do
    if [[ -e $existing || -L $existing ]]; then
      echo "after capture would overwrite existing evidence: $existing" >&2
      exit 2
    fi
  done
fi

if [[ $phase == after && ( ! -d "$bundle_dir/before" || -L "$bundle_dir/before" ) ]]; then
  echo "capture the before snapshot first; no after snapshot was written" >&2
  exit 2
fi

snapshot_dir="$bundle_dir/$phase"
if [[ -e $snapshot_dir || -L $snapshot_dir ]]; then
  echo "snapshot already exists; use a fresh private bundle: $snapshot_dir" >&2
  exit 2
fi
mkdir -m 700 -- "$snapshot_dir"

emit_value() {
  local clean_value
  clean_value=$(printf '%s' "$2" | tr '\t\n' '  ')
  printf '%s\t%s\n' "$1" "$clean_value"
}

emit_check() {
  local clean_value
  clean_value=$(printf '%s' "$3" | tr '\t\n' '  ')
  printf '%s\t%s\t%s\n' "$1" "$2" "$clean_value"
}

capture_snapshot() {
  local directory=$1
  local snapshot_phase=$2
  local kernel_release
  local config_path
  local kernel_config_sha256=unavailable
  local kernel_config_source=unavailable
  local kernel_config_status=unavailable
  local boot_id_sha256=unavailable
  local boot_id_status=unavailable
  local uptime_seconds=unavailable
  local uptime_capture_status=unavailable
  local kernel_tainted=unavailable
  local kernel_tainted_status=unavailable
  local modules_status=unavailable
  local kernel_log_status=unavailable
  local kernel_log_source=unavailable
  local systemd_state=unavailable
  local systemd_status=unavailable
  local systemd_exit_status=unavailable
  local current_process
  local current_process_status
  local proc_uptime_status
  local proc_meminfo_status
  local proc_modules_status
  local capture_status=complete
  local log_tmp="$directory/kernel.log.tmp"
  local log_stderr="$directory/kernel-log.stderr"
  local modules_tmp="$directory/modules.tsv.tmp"

  kernel_release=$(uname -r)
  config_path="/boot/config-$kernel_release"
  if [[ -r /proc/config.gz ]] && command -v gzip >/dev/null 2>&1; then
    if kernel_config_sha256=$(gzip -cd /proc/config.gz 2>/dev/null | sha256sum | awk '{print $1}') &&
       [[ -n $kernel_config_sha256 ]]; then
      kernel_config_source=/proc/config.gz
      kernel_config_status=available
    fi
  fi
  if [[ $kernel_config_status != available && -r $config_path ]]; then
    if kernel_config_sha256=$(sha256sum "$config_path" | awk '{print $1}') &&
       [[ -n $kernel_config_sha256 ]]; then
      kernel_config_source=$config_path
      kernel_config_status=available
    fi
  fi
  if [[ $kernel_config_status != available && -r "/lib/modules/$kernel_release/build/.config" ]]; then
    config_path="/lib/modules/$kernel_release/build/.config"
    if kernel_config_sha256=$(sha256sum "$config_path" | awk '{print $1}') &&
       [[ -n $kernel_config_sha256 ]]; then
      kernel_config_source=$config_path
      kernel_config_status=available
    fi
  fi

  if [[ -r /proc/sys/kernel/random/boot_id ]]; then
    if boot_id_sha256=$(sha256sum /proc/sys/kernel/random/boot_id | awk '{print $1}') &&
       [[ -n $boot_id_sha256 ]]; then
      boot_id_status=available
    fi
  fi
  if [[ -r /proc/uptime ]]; then
    if uptime_seconds=$(awk 'NR == 1 { print $1; exit }' /proc/uptime) &&
       [[ $uptime_seconds =~ ^[0-9]+([.][0-9]+)?$ ]]; then
      uptime_capture_status=available
    else
      uptime_seconds=unavailable
    fi
  fi
  if [[ -r /proc/sys/kernel/tainted ]]; then
    if kernel_tainted=$(cat /proc/sys/kernel/tainted) &&
       [[ $kernel_tainted =~ ^[0-9]+$ ]]; then
      kernel_tainted_status=available
    else
      kernel_tainted=unavailable
    fi
  fi

  if [[ -r /proc/modules ]]; then
    if {
      printf 'module\tsize_bytes\trefcount\tdependencies\tstate\n'
      awk 'NF >= 5 { print $1 "\t" $2 "\t" $3 "\t" $4 "\t" $5 }' /proc/modules |
        LC_ALL=C sort -k1,1
    } > "$modules_tmp"; then
      mv -- "$modules_tmp" "$directory/modules.tsv"
      modules_status=available
    else
      rm -f -- "$modules_tmp"
    fi
  fi

  if command -v dmesg >/dev/null 2>&1; then
    if dmesg --time-format=iso --color=never > "$log_tmp" 2> "$log_stderr"; then
      kernel_log_source=dmesg_iso
      kernel_log_status=available
    elif dmesg --color=never > "$log_tmp" 2> "$log_stderr"; then
      kernel_log_source=dmesg_default
      kernel_log_status=available
    elif dmesg > "$log_tmp" 2> "$log_stderr"; then
      kernel_log_source=dmesg_default
      kernel_log_status=available
    fi
  fi
  if [[ $kernel_log_status != available ]] && command -v journalctl >/dev/null 2>&1; then
    if journalctl --quiet -k -b -o short-iso --no-pager > "$log_tmp" 2> "$log_stderr"; then
      kernel_log_source=journalctl_current_boot
      kernel_log_status=available
    fi
  fi
  if [[ $kernel_log_status == available ]]; then
    if [[ ! -s $log_tmp ]] ||
       awk '/^-- No entries --$/ { found = 1 } END { exit !found }' "$log_tmp"; then
      kernel_log_status=unavailable
      kernel_log_source=empty_log
    fi
  fi
  if [[ $kernel_log_status == available ]]; then
    mv -- "$log_tmp" "$directory/kernel.log"
    rm -f -- "$log_stderr"
  else
    rm -f -- "$log_tmp"
  fi

  if [[ $uptime_capture_status == available ]] && cat /proc/uptime >/dev/null 2>&1; then
    proc_uptime_status=ok
  else
    proc_uptime_status=unavailable
  fi
  if [[ -r /proc/meminfo ]] && cat /proc/meminfo >/dev/null 2>&1; then
    proc_meminfo_status=ok
  else
    proc_meminfo_status=unavailable
  fi
  if [[ -r /proc/modules ]] && cat /proc/modules >/dev/null 2>&1; then
    proc_modules_status=ok
  else
    proc_modules_status=unavailable
  fi
  current_process=$(ps -p "$BASHPID" -o stat=,comm= 2>/dev/null || true)
  if [[ -n $current_process ]]; then
    current_process_status=ok
  else
    current_process_status=unavailable
  fi
  if command -v systemctl >/dev/null 2>&1; then
    systemd_status=observed
    if systemd_state=$(systemctl is-system-running 2>&1); then
      systemd_exit_status=0
    else
      systemd_exit_status=$?
    fi
    [[ -n $systemd_state ]] || systemd_state=unknown
  fi

  if [[ $kernel_config_status != available ||
        $boot_id_status != available ||
        $uptime_capture_status != available ||
        $kernel_tainted_status != available ||
        $modules_status != available ||
        $kernel_log_status != available ||
        $proc_uptime_status != ok ||
        $proc_meminfo_status != ok ||
        $proc_modules_status != ok ||
        $current_process_status != ok ]]; then
    capture_status=blocked
  fi

  {
    printf 'field\tvalue\n'
    emit_value capture_phase "$snapshot_phase"
    emit_value capture_time_utc "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    emit_value architecture "$(uname -m)"
    emit_value kernel_name "$(uname -s)"
    emit_value kernel_release "$kernel_release"
    emit_value kernel_build_string "$(uname -v)"
    emit_value boot_id_sha256 "$boot_id_sha256"
    emit_value boot_id_status "$boot_id_status"
    emit_value uptime_seconds "$uptime_seconds"
    emit_value uptime_capture_status "$uptime_capture_status"
    emit_value kernel_config_source "$kernel_config_source"
    emit_value kernel_config_sha256 "$kernel_config_sha256"
    emit_value kernel_config_status "$kernel_config_status"
    emit_value kernel_tainted "$kernel_tainted"
    emit_value kernel_tainted_status "$kernel_tainted_status"
    emit_value modules_status "$modules_status"
    emit_value kernel_log_source "$kernel_log_source"
    emit_value kernel_log_status "$kernel_log_status"
    emit_value systemd_state "$systemd_state"
    emit_value systemd_status "$systemd_status"
    emit_value systemd_exit_status "$systemd_exit_status"
    emit_value capture_status "$capture_status"
  } > "$directory/identity.tsv"

  {
    printf 'check\tstatus\tvalue\n'
    emit_check proc_uptime "$proc_uptime_status" "$uptime_seconds"
    emit_check proc_meminfo "$proc_meminfo_status" "readable"
    emit_check proc_modules "$proc_modules_status" "readable"
    emit_check current_process "$current_process_status" "$current_process"
    emit_check systemd_state "$systemd_status" "$systemd_state"
  } > "$directory/liveness.tsv"

  (
    cd -- "$directory"
    find . -maxdepth 1 -type f ! -name manifest.sha256 -print0 |
      LC_ALL=C sort -z |
      xargs -0 sha256sum
  ) > "$directory/manifest.sha256"
}

field_value() {
  awk -F '\t' -v key="$2" '$1 == key { print $2; exit }' "$1"
}

check_status() {
  awk -F '\t' -v key="$2" '$1 == key { print $2; exit }' "$1"
}

snapshot_status() {
  field_value "$1/identity.tsv" "$2"
}

compare_snapshots() {
  local comparison_dir="$bundle_dir/comparison"
  local before_dir="$bundle_dir/before"
  local after_dir="$bundle_dir/after"
  local identity_status=unchanged
  local identity_changed=0
  local identity_missing=0
  local capture_status=complete
  local uptime_status=blocked
  local liveness_status=ok
  local liveness_missing=0
  local modules_status=available
  local kernel_log_status=available
  local module_delta_status=unavailable
  local kernel_log_delta_status=unavailable
  local kernel_log_source_status=unchanged
  local systemd_state_status=unavailable
  local kernel_taint_status=unavailable
  local automated_result=review_required
  local before_value
  local after_value
  local field
  local check
  local status

  mkdir -m 700 -- "$comparison_dir"

  for field in architecture kernel_name kernel_release kernel_build_string boot_id_sha256 kernel_config_sha256; do
    before_value=$(snapshot_status "$before_dir" "$field")
    after_value=$(snapshot_status "$after_dir" "$field")
    if [[ -z $before_value || -z $after_value ||
          $before_value == unavailable || $after_value == unavailable ]]; then
      identity_missing=1
    elif [[ $before_value != "$after_value" ]]; then
      identity_changed=1
    fi
  done
  if (( identity_changed )); then
    identity_status=changed
  elif (( identity_missing )); then
    identity_status=blocked
  fi

  if [[ $(snapshot_status "$before_dir" capture_status) != complete ||
        $(snapshot_status "$after_dir" capture_status) != complete ]]; then
    capture_status=blocked
  fi

  before_value=$(snapshot_status "$before_dir" uptime_seconds)
  after_value=$(snapshot_status "$after_dir" uptime_seconds)
  if [[ $before_value =~ ^[0-9]+([.][0-9]+)?$ &&
        $after_value =~ ^[0-9]+([.][0-9]+)?$ ]]; then
    if awk -v before="$before_value" -v after="$after_value" 'BEGIN { exit !(after > before) }'; then
      uptime_status=increased
    else
      uptime_status=not_increased
    fi
  fi

  for check in proc_uptime proc_meminfo proc_modules current_process; do
    before_value=$(check_status "$before_dir/liveness.tsv" "$check")
    after_value=$(check_status "$after_dir/liveness.tsv" "$check")
    if [[ $before_value != ok || $after_value != ok ]]; then
      liveness_missing=1
    fi
  done
  if (( liveness_missing )); then
    liveness_status=blocked
  fi

  if [[ $(snapshot_status "$before_dir" modules_status) != available ||
        $(snapshot_status "$after_dir" modules_status) != available ]]; then
    modules_status=unavailable
  elif diff -u "$before_dir/modules.tsv" "$after_dir/modules.tsv" > "$comparison_dir/modules.diff"; then
    module_delta_status=unchanged
  else
    status=$?
    if (( status == 1 )); then
      module_delta_status=changed
    fi
  fi

  before_value=$(snapshot_status "$before_dir" kernel_log_source)
  after_value=$(snapshot_status "$after_dir" kernel_log_source)
  if [[ $before_value != "$after_value" ||
        $(snapshot_status "$before_dir" kernel_log_status) != available ||
        $(snapshot_status "$after_dir" kernel_log_status) != available ]]; then
    kernel_log_source_status=changed_or_unavailable
    kernel_log_status=unavailable
  elif diff -u "$before_dir/kernel.log" "$after_dir/kernel.log" > "$comparison_dir/kernel-log.diff"; then
    kernel_log_delta_status=unchanged
  else
    status=$?
    if (( status == 1 )); then
      kernel_log_delta_status=changed
    fi
  fi

  before_value=$(snapshot_status "$before_dir" systemd_state)
  after_value=$(snapshot_status "$after_dir" systemd_state)
  if [[ $before_value != unavailable && $after_value != unavailable ]]; then
    if [[ $before_value == "$after_value" ]]; then
      systemd_state_status=unchanged
    else
      systemd_state_status=changed
    fi
  fi

  before_value=$(snapshot_status "$before_dir" kernel_tainted)
  after_value=$(snapshot_status "$after_dir" kernel_tainted)
  if [[ $before_value != unavailable && $after_value != unavailable ]]; then
    if [[ $before_value == "$after_value" ]]; then
      kernel_taint_status=unchanged
    else
      kernel_taint_status=changed
    fi
  fi

  if [[ $identity_status == changed ||
        $uptime_status == not_increased ]]; then
    automated_result=fail
  elif [[ $capture_status != complete ||
          $identity_status == blocked ||
          $uptime_status == blocked ||
          $liveness_status == blocked ||
          $modules_status != available ||
          $module_delta_status == unavailable ||
          $kernel_taint_status == unavailable ||
          $kernel_log_status != available ||
          $kernel_log_delta_status == unavailable ]]; then
    automated_result=blocked
  fi

  {
    printf 'field\tvalue\n'
    emit_value kernel_identity_status "$identity_status"
    emit_value capture_status "$capture_status"
    emit_value uptime_status "$uptime_status"
    emit_value liveness_status "$liveness_status"
    emit_value module_inventory_status "$modules_status"
    emit_value module_delta_status "$module_delta_status"
    emit_value kernel_log_source_status "$kernel_log_source_status"
    emit_value kernel_log_delta_status "$kernel_log_delta_status"
    emit_value systemd_state_status "$systemd_state_status"
    emit_value kernel_taint_status "$kernel_taint_status"
    emit_value automated_result "$automated_result"
    emit_value reviewer_required yes
  } > "$comparison_dir/comparison.tsv"

  local manifest_tmp
  manifest_tmp=$(mktemp -- "$bundle_dir/.manifest.sha256.tmp.XXXXXX")
  if ! (
    cd -- "$bundle_dir"
    find before after comparison -type f -print0 |
      LC_ALL=C sort -z |
      xargs -0 sha256sum
  ) > "$manifest_tmp"; then
    rm -f -- "$manifest_tmp"
    return 2
  fi
  if ! mv -fT -- "$manifest_tmp" "$bundle_dir/manifest.sha256"; then
    rm -f -- "$manifest_tmp"
    return 2
  fi

  local manifest_sha256
  manifest_sha256=$(sha256sum "$bundle_dir/manifest.sha256" | awk '{print $1}')
  printf 'automated_result\t%s\n' "$automated_result"
  printf 'bundle_manifest\t%s\n' "$bundle_path/manifest.sha256"
  printf 'bundle_manifest_sha256\t%s\n' "$manifest_sha256"

  case "$automated_result" in
    fail) return 1 ;;
    blocked) return 2 ;;
    review_required) return 0 ;;
  esac
}

capture_snapshot "$snapshot_dir" "$phase"
if [[ $phase == before ]]; then
  printf 'capture_status\t%s\n' "$(snapshot_status "$snapshot_dir" capture_status)"
  if [[ $(snapshot_status "$snapshot_dir" capture_status) != complete ]]; then
    echo "pre-run evidence is incomplete; do not start hosted-XNU" >&2
    exit 2
  fi
  printf 'snapshot_manifest_sha256\t%s\n' "$(sha256sum "$snapshot_dir/manifest.sha256" | awk '{print $1}')"
  exit 0
fi

compare_snapshots

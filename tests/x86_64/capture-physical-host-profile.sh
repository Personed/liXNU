#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Capture Linux host inputs for a later physical hosted-XNU acceptance run.
set -euo pipefail

if (( $# > 1 )); then
  echo "usage: $0 [PHASE]" >&2
  exit 2
fi
phase=unspecified
if (( $# == 1 )); then
  phase=$1
fi
if [[ ! $phase =~ ^[A-Za-z0-9._-]+$ ]]; then
  echo "phase must contain only letters, digits, dot, underscore, or hyphen" >&2
  exit 2
fi
architecture=$(uname -m)
if [[ $architecture != x86_64 ]]; then
  echo "this collector is for x86_64 Linux hosts, got: $architecture" >&2
  exit 1
fi

emit() {
  printf '%s\t%s\n' "$1" "$2"
}

cpu_value() {
  awk -F: -v wanted="$1" '
    {
      key = $1
      sub(/^[ \t]+/, "", key)
      sub(/[ \t]+$/, "", key)
      if (key == wanted) {
        value = $2
        sub(/^[ \t]+/, "", value)
        sub(/[ \t]+$/, "", value)
        print value
        exit
      }
    }
  ' /proc/cpuinfo
}

emit profile_version 2
emit capture_phase "$phase"
emit capture_time_utc "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
emit architecture "$architecture"
emit kernel_release "$(uname -r)"
emit kernel_build_string "$(uname -v)"
distro_name=$(awk -F= '$1 == "PRETTY_NAME" {gsub(/^"|"$/, "", $2); print $2; exit}' /etc/os-release 2>/dev/null || true)
if [[ -z $distro_name ]]; then
  distro_name=unavailable
fi
emit distribution "$distro_name"
page_size=$(getconf PAGE_SIZE 2>/dev/null || true)
if [[ -z $page_size ]]; then
  page_size=unavailable
fi
emit page_size_bytes "$page_size"
emit cpu_online_list "$(cat /sys/devices/system/cpu/online 2>/dev/null || echo unavailable)"
emit cpu_vendor "$(cpu_value vendor_id)"
emit cpu_family "$(cpu_value "cpu family")"
emit cpu_model "$(cpu_value model)"
emit cpu_stepping "$(cpu_value stepping)"
emit cpu_microcode "$(cpu_value microcode)"
emit cpu_model_name "$(cpu_value "model name")"

cpu_records=$(awk -v RS="" -v FS="\n" '
  function trim(value) {
    sub(/^[ \t]+/, "", value)
    sub(/[ \t]+$/, "", value)
    return value
  }
  {
    cpu = vendor = family = model = stepping = microcode = model_name = flags = ""
    for (i = 1; i <= NF; i++) {
      line = $i
      key = line
      sub(/:.*/, "", key)
      key = trim(key)
      value = line
      sub(/^[^:]*:[ \t]*/, "", value)
      if (key == "processor") cpu = trim(value)
      else if (key == "vendor_id") vendor = trim(value)
      else if (key == "cpu family") family = trim(value)
      else if (key == "model") model = trim(value)
      else if (key == "stepping") stepping = trim(value)
      else if (key == "microcode") microcode = trim(value)
      else if (key == "model name") model_name = trim(value)
      else if (key == "flags") flags = trim(value)
    }
    if (cpu != "")
      print "cpu_record\t" cpu "\t" vendor "\t" family "\t" model "\t" stepping "\t" microcode "\t" model_name "\t" flags
  }
' /proc/cpuinfo)
printf 'cpu_record\tcpu_index\tvendor_id\tfamily\tmodel\tstepping\tmicrocode\tmodel_name\tlinux_reported_flags\n'
if [[ -n $cpu_records ]]; then
  printf '%s\n' "$cpu_records"
fi

topology_source=unavailable_lscpu_missing
if command -v lscpu >/dev/null 2>&1; then
  if lscpu_output=$(LC_ALL=C lscpu 2>/dev/null) && [[ -n $lscpu_output ]]; then
    topology_source=lscpu
    printf '%s\n' "$lscpu_output" | awk -F: '
      /^CPU\(s\):/ { key = "logical_cpu_count" }
      /^On-line CPU\(s\) list:/ { key = "lscpu_online_cpu_list" }
      /^Thread\(s\) per core:/ { key = "threads_per_core" }
      /^Core\(s\) per socket:/ { key = "cores_per_socket" }
      /^Socket\(s\):/ { key = "sockets" }
      /^NUMA node\(s\):/ { key = "numa_nodes" }
      key != "" {
        value = $2
        sub(/^[ \t]+/, "", value)
        sub(/[ \t]+$/, "", value)
        print key "\t" value
        key = ""
      }
    '
  else
    topology_source=unavailable_lscpu_failed
  fi
fi
emit topology_source "$topology_source"
if [[ $topology_source != lscpu ]]; then
  emit logical_cpu_count "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo unavailable)"
fi

awk '
  /^(MemTotal|MemAvailable):/ {
    key = $1
    sub(/:$/, "", key)
    print "memory_" key "\t" $2 " " $3
  }
' /proc/meminfo
memory_args=$(awk '{
  for (i = 1; i <= NF; i++) {
    if ($i ~ /^(mem=|memmap=|crashkernel=)/) {
      printf "%s%s", separator, $i
      separator = " "
    }
  }
}' /proc/cmdline)
if [[ -z $memory_args ]]; then
  memory_args=none
fi
emit memory_limit_boot_arguments "$memory_args"

systemd_detect_virt=$(command -v systemd-detect-virt 2>/dev/null || true)
virtualization_detector=unavailable
probe_virtualization() {
  local mode=$1
  local output= identifier= status= exit_code=
  if [[ -z $systemd_detect_virt ]]; then
    status=unavailable
    identifier=unavailable
    exit_code=unavailable
  elif output=$("$systemd_detect_virt" "--$mode" 2>/dev/null); then
    status=detected
    identifier=$output
    exit_code=0
    if [[ $mode == vm ]]; then
      virtualization_detector=$output
    fi
  else
    exit_code=$?
    identifier=$output
    if (( exit_code == 1 )); then
      status=not_detected
    else
      status=error
    fi
    if [[ $mode == vm ]]; then
      virtualization_detector=none-detected
    fi
  fi
  printf -v "virtualization_${mode}_status" '%s' "$status"
  printf -v "virtualization_${mode}_identifier" '%s' "$identifier"
  printf -v "virtualization_${mode}_exit_code" '%s' "$exit_code"
}
probe_virtualization vm
probe_virtualization container
emit virtualization_detector "$virtualization_detector"
emit virtualization_vm_status "$virtualization_vm_status"
emit virtualization_vm_identifier "$virtualization_vm_identifier"
emit virtualization_vm_exit_code "$virtualization_vm_exit_code"
emit virtualization_container_status "$virtualization_container_status"
emit virtualization_container_identifier "$virtualization_container_identifier"
emit virtualization_container_exit_code "$virtualization_container_exit_code"

release=$(uname -r)
config_source=unavailable
config_path=
if [[ -r /proc/config.gz ]] && command -v gzip >/dev/null 2>&1; then
  config_source=proc_config_gz_running_kernel
elif [[ -r /boot/config-$release ]]; then
  config_source=boot_config_for_release_unverified
  config_path=/boot/config-$release
elif [[ -r /lib/modules/$release/build/.config ]]; then
  config_source=build_tree_config_for_release_unverified
  config_path=/lib/modules/$release/build/.config
fi
emit kernel_config_source "$config_source"
if command -v sha256sum >/dev/null 2>&1; then
  if [[ $config_source == proc_config_gz_running_kernel ]]; then
    if config_hash=$(gzip -cd /proc/config.gz 2>/dev/null | sha256sum | awk '{print $1}'); then
      emit kernel_config_sha256 "$config_hash"
    else
      emit kernel_config_sha256 unavailable
    fi
  elif [[ -n $config_path ]]; then
    emit kernel_config_sha256 "$(sha256sum "$config_path" | awk '{print $1}')"
  else
    emit kernel_config_sha256 unavailable
  fi
else
  emit kernel_config_sha256 unavailable_sha256sum_missing
fi

config_pattern='^(CONFIG_(DEBUG_ENTRY|HAVE_NOINSTR_VALIDATION|MITIGATION_CALL_DEPTH_TRACKING|MITIGATION_PAGE_TABLE_ISOLATION|MITIGATION_RETHUNK|NOINSTR_VALIDATION|OBJTOOL|PREEMPT_COUNT|PREEMPTION|SMP|X86_5LEVEL|X86_FRED)=|# CONFIG_(DEBUG_ENTRY|HAVE_NOINSTR_VALIDATION|MITIGATION_CALL_DEPTH_TRACKING|MITIGATION_PAGE_TABLE_ISOLATION|MITIGATION_RETHUNK|NOINSTR_VALIDATION|OBJTOOL|PREEMPT_COUNT|PREEMPTION|SMP|X86_5LEVEL|X86_FRED) is not set$)'
if [[ $config_source == proc_config_gz_running_kernel ]]; then
  config_lines=$(gzip -cd /proc/config.gz 2>/dev/null | grep -E "$config_pattern" || true)
elif [[ -n $config_path ]]; then
  config_lines=$(grep -E "$config_pattern" "$config_path" || true)
else
  config_lines=
fi
if [[ -n $config_lines ]]; then
  while IFS= read -r config_line; do
    emit kernel_config_symbol "$config_line"
  done <<< "$config_lines"
fi

if command -v cc >/dev/null 2>&1; then
  emit system_compiler_context "$(cc --version 2>/dev/null | sed -n '1p')"
else
  emit system_compiler_context unavailable
fi

if (( EUID != 0 )); then
  emit dimm_inventory_status unavailable_requires_root
elif ! command -v dmidecode >/dev/null 2>&1; then
  emit dimm_inventory_status unavailable_dmidecode_missing
else
  if dimm_records=$(dmidecode --type 17 2>/dev/null | awk -F: '
    function trim(value) {
      sub(/^[ \t]+/, "", value)
      sub(/[ \t]+$/, "", value)
      return value
    }
    function bytes_for(raw, value, unit) {
      value = raw
      sub(/[ \t].*$/, "", value)
      unit = raw
      sub(/^[^ \t]+[ \t]*/, "", unit)
      if (unit == "TB") return value * 1024 * 1024 * 1024 * 1024
      if (unit == "GB") return value * 1024 * 1024 * 1024
      if (unit == "MB") return value * 1024 * 1024
      if (unit == "KB") return value * 1024
      return -1
    }
    function emit_device(bytes) {
      if (!in_device || size == "" || size == "No Module Installed") return
      count++
      print "dimm_record\t" size "\t" form_factor "\t" memory_type "\t" speed "\t" configured_speed
      bytes = bytes_for(size)
      if (bytes < 0) unknown_capacity = 1
      else total_bytes += bytes
    }
    /^Memory Device$/ {
      emit_device()
      in_device = 1
      size = form_factor = memory_type = speed = configured_speed = ""
      next
    }
    in_device && /^[ \t]+Size:/ {
      value = $0
      sub(/^[ \t]*Size:[ \t]*/, "", value)
      size = trim(value)
      next
    }
    in_device && /^[ \t]+Form Factor:/ {
      value = $0
      sub(/^[ \t]*Form Factor:[ \t]*/, "", value)
      form_factor = trim(value)
      next
    }
    in_device && /^[ \t]+Type:/ {
      value = $0
      sub(/^[ \t]*Type:[ \t]*/, "", value)
      memory_type = trim(value)
      next
    }
    in_device && /^[ \t]+Speed:/ {
      value = $0
      sub(/^[ \t]*Speed:[ \t]*/, "", value)
      speed = trim(value)
      next
    }
    in_device && /^[ \t]+Configured Memory Speed:/ {
      value = $0
      sub(/^[ \t]*Configured Memory Speed:[ \t]*/, "", value)
      configured_speed = trim(value)
      next
    }
    END {
      emit_device()
      if (count == 0)
        print "installed_dimm_count\tunknown_no_populated_type17_records"
      else
        print "installed_dimm_count\t" count
      if (count == 0)
        print "installed_dimm_total_bytes\tunknown_no_populated_type17_records"
      else if (unknown_capacity)
        print "installed_dimm_total_bytes\tunknown"
      else
        printf "installed_dimm_total_bytes\t%.0f\n", total_bytes
    }
  '); then
    emit dimm_inventory_status collected_from_firmware
    printf 'dimm_record\tsize\tform_factor\ttype\tspeed\tconfigured_speed\n'
    printf '%s\n' "$dimm_records"
  else
    emit dimm_inventory_status unavailable_dmidecode_failed
  fi
fi

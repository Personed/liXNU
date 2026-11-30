#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Prepare the SDK include overlay used by native and PureDarwin kext builds.

xnulinux_prepare_sdk_links() {
  local dvm netinc=$2 need_hid=${3:-false} sdk headers family
  dvm=$(CDPATH= cd -- "$1" >/dev/null && pwd -P) || return
  mkdir -p -- "$netinc/IOKit"
  for sdk in "$dvm"/toolchains/sdks/*.sdk; do
    headers="$sdk/System/Library/Frameworks/Kernel.framework/Headers"
    [ -f "$headers/IOKit/storage/IOBlockStorageDevice.h" ] || continue
    if [ "$need_hid" = true ] && [ ! -f "$headers/IOKit/hid/IOHIDDevice.h" ]; then
      continue
    fi
    for family in storage hid hidsystem graphics; do
      ln -sfn "$headers/IOKit/$family" "$netinc/IOKit/$family"
    done
    ln -sfn "$sdk/usr/include/TargetConditionals.h" "$netinc/TargetConditionals.h"
    ln -sfn "$headers/HIDDriverKit" "$netinc/HIDDriverKit"
    break
  done
}

if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  set -euo pipefail
  [ "$#" -eq 2 ] || { echo "usage: $0 DVM NETINC" >&2; exit 2; }
  xnulinux_prepare_sdk_links "$1" "$2"
fi

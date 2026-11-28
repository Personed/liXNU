#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Test-harness wrapper: run QEMU in TCG by dropping run-qemu.sh's -enable-kvm.
args=()
for a in "$@"; do
    [ "$a" = "-enable-kvm" ] || args+=("$a")
done
exec /usr/bin/qemu-system-x86_64 -accel tcg "${args[@]}"

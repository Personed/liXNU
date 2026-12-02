#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -Eeuo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
PACKAGER="$ROOT_DIR/scripts/x86_64/prepare-recovery-disk.sh"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "$TMP_DIR"' EXIT

EFI_DIR="$TMP_DIR/EFI"
RECOVERY_DIR="$TMP_DIR/recovery"
mkdir -p "$EFI_DIR/BOOT" "$EFI_DIR/OC/Drivers" "$RECOVERY_DIR"
printf 'bootloader\n' >"$EFI_DIR/BOOT/BOOTx64.efi"
printf 'OpenCore\n' >"$EFI_DIR/OC/OpenCore.efi"
printf 'config\n' >"$EFI_DIR/OC/config.plist"
printf 'OpenRuntime\n' >"$EFI_DIR/OC/Drivers/OpenRuntime.efi"
printf 'Recovery image\n' >"$RECOVERY_DIR/BaseSystem.dmg"
printf 'Recovery chunklist\n' >"$RECOVERY_DIR/BaseSystem.chunklist"

if "$PACKAGER" "$TMP_DIR/recovery.raw" "$EFI_DIR" "$RECOVERY_DIR" >"$TMP_DIR/packager.log" 2>&1; then
  printf 'FAIL: packager accepted EFI without the active HFS+ driver\n' >&2
  exit 1
fi
grep -Fq 'required OpenCore HFS+ driver is missing' "$TMP_DIR/packager.log" \
  || { cat "$TMP_DIR/packager.log" >&2; printf 'FAIL: missing-driver diagnostic not reported\n' >&2; exit 1; }
[[ ! -e "$TMP_DIR/recovery.raw" ]] || { printf 'FAIL: packager created an image with incomplete EFI\n' >&2; exit 1; }

printf 'PASS: recovery preflight rejects EFI without OpenHfsPlus.efi before QEMU disk tools run\n'

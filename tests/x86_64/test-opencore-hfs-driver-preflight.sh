#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -Eeuo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
PACKAGER="$ROOT_DIR/scripts/x86_64/prepare-recovery-disk.sh"
MCE_INFO_FIXTURE="$ROOT_DIR/tests/x86_64/fixtures/AppleMCEReporterDisabler/Contents/Info.plist"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "$TMP_DIR"' EXIT

EFI_DIR="$TMP_DIR/EFI"
RECOVERY_DIR="$TMP_DIR/recovery"
mkdir -p "$EFI_DIR/BOOT" "$EFI_DIR/OC/Drivers" \
  "$EFI_DIR/OC/Kexts/AppleMCEReporterDisabler.kext/Contents" "$RECOVERY_DIR"
printf 'bootloader\n' >"$EFI_DIR/BOOT/BOOTx64.efi"
printf 'OpenCore\n' >"$EFI_DIR/OC/OpenCore.efi"
printf 'OpenRuntime\n' >"$EFI_DIR/OC/Drivers/OpenRuntime.efi"
printf 'OpenHfsPlus\n' >"$EFI_DIR/OC/Drivers/OpenHfsPlus.efi"
cp -- "$MCE_INFO_FIXTURE" "$EFI_DIR/OC/Kexts/AppleMCEReporterDisabler.kext/Contents/Info.plist"
printf 'Recovery image\n' >"$RECOVERY_DIR/BaseSystem.dmg"
printf 'Recovery chunklist\n' >"$RECOVERY_DIR/BaseSystem.chunklist"
python3 - "$EFI_DIR/OC/config.plist" <<'PY'
import plistlib
import sys

config = {
    "Kernel": {
        "Add": [
            {
                "BundlePath": "AppleMCEReporterDisabler.kext",
                "Enabled": True,
            }
        ]
    },
    "UEFI": {
        "Drivers": [
            {
                "Enabled": True,
                "Path": "OpenHfsPlus.efi",
            }
        ]
    },
}
with open(sys.argv[1], "wb") as output:
    plistlib.dump(config, output)
PY

expect_failure() {
  local name="$1" expected="$2" efi_dir="$3"
  local output="$TMP_DIR/$name.raw" log="$TMP_DIR/$name.log"
  if "$PACKAGER" "$output" "$efi_dir" "$RECOVERY_DIR" >"$log" 2>&1; then
    printf 'FAIL: packager unexpectedly accepted %s\n' "$name" >&2
    exit 1
  fi
  grep -Fq -- "$expected" "$log" || {
    cat "$log" >&2
    printf 'FAIL: %s did not report: %s\n' "$name" "$expected" >&2
    exit 1
  }
  [[ ! -e "$output" ]] || { printf 'FAIL: %s created an output image\n' "$name" >&2; exit 1; }
}

MISSING_HFS_EFI="$TMP_DIR/missing HFS+ driver"
cp -a -- "$EFI_DIR" "$MISSING_HFS_EFI"
rm -f -- "$MISSING_HFS_EFI/OC/Drivers/OpenHfsPlus.efi"
expect_failure missing-hfs-driver 'required OpenCore HFS+ driver is missing' "$MISSING_HFS_EFI"

MISMATCHED_HFS_EFI="$TMP_DIR/mismatched HFS+ driver"
cp -a -- "$EFI_DIR" "$MISMATCHED_HFS_EFI"
rm -f -- "$MISMATCHED_HFS_EFI/OC/Drivers/OpenHfsPlus.efi"
printf 'inactive HfsPlus\n' >"$MISMATCHED_HFS_EFI/OC/Drivers/HfsPlus.efi"
expect_failure mismatched-hfs-driver \
  'enabled HFS+ driver is missing from EFI tree: OpenHfsPlus.efi' "$MISMATCHED_HFS_EFI"

ALTERED_INFO_EFI="$TMP_DIR/altered MCE Info.plist with unchanged identity"
cp -a -- "$EFI_DIR" "$ALTERED_INFO_EFI"
python3 - "$ALTERED_INFO_EFI/OC/Kexts/AppleMCEReporterDisabler.kext/Contents/Info.plist" <<'PY'
import plistlib
import sys

path = sys.argv[1]
with open(path, "rb") as source:
    bundle = plistlib.load(source)
assert bundle.get("CFBundleIdentifier") == "org.xlnc.disabler.MCEReporter"
assert bundle.get("CFBundleVersion") == "1.2"
bundle["CFBundleName"] = "Altered metadata with unchanged bundle identity"
with open(path, "wb") as output:
    plistlib.dump(bundle, output)
with open(path, "rb") as source:
    altered_bundle = plistlib.load(source)
assert altered_bundle.get("CFBundleIdentifier") == "org.xlnc.disabler.MCEReporter"
assert altered_bundle.get("CFBundleVersion") == "1.2"
PY
expect_failure altered-mce-info-plist \
  'AppleMCEReporterDisabler.kext Contents/Info.plist SHA-256 does not match the pinned source' "$ALTERED_INFO_EFI"

MINIMAL_PATH="$TMP_DIR/minimal-path"
mkdir -p -- "$MINIMAL_PATH"
for command_name in bash basename dirname realpath python3; do
  ln -s -- "$(command -v -- "$command_name")" "$MINIMAL_PATH/$command_name"
done
expect_valid_preflight() {
  local name="$1" efi_dir="$2"
  local output="$TMP_DIR/$name.raw" log="$TMP_DIR/$name.log"
  if PATH="$MINIMAL_PATH" "$PACKAGER" "$output" "$efi_dir" "$RECOVERY_DIR" >"$log" 2>&1; then
    printf 'FAIL: packager unexpectedly completed without image tools for %s\n' "$name" >&2
    exit 1
  fi
  grep -Fq 'required command not found: qemu-img' "$log" || {
    cat "$log" >&2
    printf 'FAIL: valid %s preflight did not reach the image-tool check\n' "$name" >&2
    exit 1
  }
  [[ ! -e "$output" ]] || { printf 'FAIL: %s preflight created an output image\n' "$name" >&2; exit 1; }
}

expect_valid_preflight open-hfs-plus "$EFI_DIR"

ALTERNATE_HFS_EFI="$TMP_DIR/valid alternate HFS+ driver"
cp -a -- "$EFI_DIR" "$ALTERNATE_HFS_EFI"
rm -f -- "$ALTERNATE_HFS_EFI/OC/Drivers/OpenHfsPlus.efi"
printf 'active HfsPlus\n' >"$ALTERNATE_HFS_EFI/OC/Drivers/HfsPlus.efi"
python3 - "$ALTERNATE_HFS_EFI/OC/config.plist" <<'PY'
import plistlib
import sys

path = sys.argv[1]
with open(path, "rb") as source:
    config = plistlib.load(source)
config["UEFI"]["Drivers"][0]["Path"] = "HfsPlus.efi"
with open(path, "wb") as output:
    plistlib.dump(config, output)
PY
expect_valid_preflight legacy-hfs-plus "$ALTERNATE_HFS_EFI"

printf 'PASS: recovery preflight checks pinned MCE metadata and the enabled HFS+ driver before image tools\n'

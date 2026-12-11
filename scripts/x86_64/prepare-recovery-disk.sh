#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -Eeuo pipefail

fail() {
  printf 'xnulinux recovery disk: %s\n' "$*" >&2
  exit 2
}

usage() {
  cat <<'USAGE'
Usage: prepare-recovery-disk.sh OUTPUT.raw EFI_DIR RECOVERY_DIR

Create a sparse 4 GiB GPT/FAT32 UEFI disk containing OpenCore EFI files and an
Apple recovery image. EFI_DIR must contain BOOT/BOOTx64.efi, OC/OpenCore.efi,
config.plist with the enabled AMD AppleMCEReporterDisabler profile, OpenRuntime.efi,
an HFS+ driver, and AppleMCEReporterDisabler.kext; RECOVERY_DIR must contain the
paired BaseSystem.dmg/.chunklist or RecoveryImage.dmg/.chunklist.
The output is a boot source; create a separate writable INSTALL_DISK for macOS.
USAGE
}

[[ "$#" == 3 ]] || { usage >&2; exit 2; }

OUTPUT_ARG="$1"
EFI_DIR_ARG="$2"
RECOVERY_DIR_ARG="$3"
[[ -d "$EFI_DIR_ARG" ]] || fail "EFI_DIR is not a directory: $EFI_DIR_ARG"
[[ -d "$RECOVERY_DIR_ARG" ]] || fail "RECOVERY_DIR is not a directory: $RECOVERY_DIR_ARG"
EFI_DIR="$(realpath -e -- "$EFI_DIR_ARG")" || fail 'could not resolve EFI_DIR'
RECOVERY_DIR="$(realpath -e -- "$RECOVERY_DIR_ARG")" || fail 'could not resolve RECOVERY_DIR'

for path in "$EFI_DIR/BOOT/BOOTx64.efi" "$EFI_DIR/OC/OpenCore.efi" \
  "$EFI_DIR/OC/config.plist" "$EFI_DIR/OC/Drivers/OpenRuntime.efi"; do
  [[ -s "$path" ]] || fail "required OpenCore file is missing or empty: $path"
done
if [[ ! -s "$EFI_DIR/OC/Drivers/OpenHfsPlus.efi" && ! -s "$EFI_DIR/OC/Drivers/HfsPlus.efi" ]]; then
  fail 'required OpenCore HFS+ driver is missing (expected OpenHfsPlus.efi or HfsPlus.efi)'
fi
MCE_REPORTER_KEXT="$EFI_DIR/OC/Kexts/AppleMCEReporterDisabler.kext"
MCE_REPORTER_PLIST="$MCE_REPORTER_KEXT/Contents/Info.plist"
[[ -d "$MCE_REPORTER_KEXT" && -s "$MCE_REPORTER_PLIST" ]] \
  || fail 'required AMD kext is missing or empty: AppleMCEReporterDisabler.kext'
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
python3 - "$EFI_DIR/OC/config.plist" "$MCE_REPORTER_PLIST" "$EFI_DIR/OC/Drivers" "$SCRIPT_DIR" <<'PY'
import hashlib
import os
import plistlib
import stat
import sys

sys.path.insert(0, sys.argv[4])
from configure_opencore_amd import APPLE_MCE_REPORTER_INFO_SHA256


def reject(message):
    print(f"xnulinux recovery disk: {message}", file=sys.stderr)
    raise SystemExit(2)


try:
    with open(sys.argv[1], "rb") as source:
        config = plistlib.load(source)
    with open(sys.argv[2], "rb") as source:
        info_bytes = source.read()
    bundle = plistlib.loads(info_bytes)
except (OSError, plistlib.InvalidFileException, ValueError):
    reject("config.plist or AppleMCEReporterDisabler.kext Info.plist is invalid")

actual_sha256 = hashlib.sha256(info_bytes).hexdigest()
if actual_sha256 != APPLE_MCE_REPORTER_INFO_SHA256:
    reject(
        "AppleMCEReporterDisabler.kext Contents/Info.plist SHA-256 does not match the pinned source "
        f"(expected {APPLE_MCE_REPORTER_INFO_SHA256}, got {actual_sha256})"
    )

if not isinstance(config, dict) or not isinstance(bundle, dict):
    reject("config.plist and AppleMCEReporterDisabler.kext Info.plist must contain dictionaries")
kernel = config.get("Kernel")
if not isinstance(kernel, dict) or not isinstance(kernel.get("Add"), list):
    reject("config.plist Kernel.Add must be an array")
entries = [
    entry
    for entry in kernel["Add"]
    if isinstance(entry, dict) and entry.get("BundlePath") == "AppleMCEReporterDisabler.kext"
]
if (
    len(entries) != 1
    or entries[0].get("Enabled") is not True
    or bundle.get("CFBundleIdentifier") != "org.xlnc.disabler.MCEReporter"
    or bundle.get("CFBundleVersion") != "1.2"
):
    reject("AppleMCEReporterDisabler.kext must be enabled in config.plist and have the expected bundle identity")

uefi = config.get("UEFI")
if not isinstance(uefi, dict) or not isinstance(uefi.get("Drivers"), list):
    reject("config.plist UEFI.Drivers must be an array")
hfs_drivers = [
    entry
    for entry in uefi["Drivers"]
    if isinstance(entry, dict)
    and entry.get("Path") in {"OpenHfsPlus.efi", "HfsPlus.efi"}
    and entry.get("Enabled") is True
]
if not hfs_drivers:
    reject("config.plist must enable an HFS+ driver (OpenHfsPlus.efi or HfsPlus.efi)")
for hfs_driver in hfs_drivers:
    enabled_hfs_driver = hfs_driver["Path"]
    driver_path = os.path.join(sys.argv[3], enabled_hfs_driver)
    try:
        driver_stat = os.lstat(driver_path)
    except OSError:
        reject(f"enabled HFS+ driver is missing from EFI tree: {enabled_hfs_driver}")
    if not stat.S_ISREG(driver_stat.st_mode) or driver_stat.st_size == 0:
        reject(f"enabled HFS+ driver is missing or empty in EFI tree: {enabled_hfs_driver}")
PY

RECOVERY_FILES=()
if [[ -s "$RECOVERY_DIR/BaseSystem.dmg" && -s "$RECOVERY_DIR/BaseSystem.chunklist" ]]; then
  RECOVERY_FILES=("$RECOVERY_DIR/BaseSystem.dmg" "$RECOVERY_DIR/BaseSystem.chunklist")
elif [[ -s "$RECOVERY_DIR/RecoveryImage.dmg" && -s "$RECOVERY_DIR/RecoveryImage.chunklist" ]]; then
  RECOVERY_FILES=("$RECOVERY_DIR/RecoveryImage.dmg" "$RECOVERY_DIR/RecoveryImage.chunklist")
else
  fail 'RECOVERY_DIR must contain a matching BaseSystem or RecoveryImage .dmg/.chunklist pair'
fi

OUTPUT_PARENT_ARG="$(dirname -- "$OUTPUT_ARG")"
OUTPUT_NAME="$(basename -- "$OUTPUT_ARG")"
[[ "$OUTPUT_NAME" != . && "$OUTPUT_NAME" != / ]] || fail 'OUTPUT.raw must name a file'
[[ -d "$OUTPUT_PARENT_ARG" ]] || fail "output directory does not exist: $OUTPUT_PARENT_ARG"
OUTPUT_PARENT="$(realpath -e -- "$OUTPUT_PARENT_ARG")" || fail 'could not resolve output directory'
OUTPUT="$OUTPUT_PARENT/$OUTPUT_NAME"
[[ ! -e "$OUTPUT" && ! -L "$OUTPUT" ]] || fail "output already exists: $OUTPUT"
[[ -w "$OUTPUT_PARENT" && -x "$OUTPUT_PARENT" ]] || fail "output directory is not writable: $OUTPUT_PARENT"

for command_name in qemu-img sgdisk mformat mmd mcopy mdir mtype mktemp realpath python3; do
  command -v -- "$command_name" >/dev/null 2>&1 || fail "required command not found: $command_name"
done

TMP_DIR="$(mktemp -d --tmpdir="$OUTPUT_PARENT" ".${OUTPUT_NAME}.tmp.XXXXXX")" \
  || fail 'could not create a temporary output directory'
cleanup() {
  rm -rf -- "$TMP_DIR"
}
trap cleanup EXIT
TEMP_IMAGE="$TMP_DIR/recovery.raw"
GPT_SECTOR_SIZE=512
EFI_START_SECTOR=2048
EFI_PARTITION_BYTES=$((3 * 1024 * 1024 * 1024))
EFI_PARTITION_SECTORS=$((EFI_PARTITION_BYTES / GPT_SECTOR_SIZE))
EFI_END_SECTOR=$((EFI_START_SECTOR + EFI_PARTITION_SECTORS - 1))
EFI_OFFSET_BYTES=$((EFI_START_SECTOR * GPT_SECTOR_SIZE))

qemu-img create -q -f raw "$TEMP_IMAGE" 4G || fail 'could not create the raw image'
sgdisk --zap-all --new=1:"$EFI_START_SECTOR":"$EFI_END_SECTOR" --typecode=1:ef00 --change-name=1:TAHOE-RECOVERY \
  "$TEMP_IMAGE" >/dev/null || fail 'could not create the GPT EFI System Partition'
sgdisk --verify "$TEMP_IMAGE" >/dev/null || fail 'the generated GPT did not validate'

MTOOLS_DRIVE="$TEMP_IMAGE@@$EFI_OFFSET_BYTES"
mformat -i "$MTOOLS_DRIVE" -T "$EFI_PARTITION_SECTORS" -F -v TAHOEREC :: \
  || fail 'could not format the EFI System Partition as FAT32'
mmd -i "$MTOOLS_DRIVE" ::/EFI || fail 'could not create the EFI directory'
mcopy -s -i "$MTOOLS_DRIVE" "$EFI_DIR/BOOT" "$EFI_DIR/OC" ::/EFI/ \
  || fail 'could not copy the OpenCore EFI tree'
mmd -i "$MTOOLS_DRIVE" ::/com.apple.recovery.boot \
  || fail 'could not create the Apple recovery directory'
mcopy -i "$MTOOLS_DRIVE" "${RECOVERY_FILES[@]}" ::/com.apple.recovery.boot/ \
  || fail 'could not copy the Apple recovery image and chunklist'

mdir -i "$MTOOLS_DRIVE" ::/EFI/BOOT/BOOTx64.efi >/dev/null \
  || fail 'BOOTx64.efi is missing from the generated image'
mdir -i "$MTOOLS_DRIVE" ::/EFI/OC/OpenCore.efi >/dev/null \
  || fail 'OpenCore.efi is missing from the generated image'
mdir -i "$MTOOLS_DRIVE" "::/com.apple.recovery.boot/${RECOVERY_FILES[0]##*/}" >/dev/null \
  || fail 'the recovery image is missing from the generated image'
python3 "$SCRIPT_DIR/verify_recovery_pair.py" "$MTOOLS_DRIVE" \
  "${RECOVERY_FILES[0]##*/}" "${RECOVERY_FILES[1]##*/}"

chmod 600 -- "$TEMP_IMAGE" || fail 'could not restrict recovery image permissions to the current user'
mv -n -- "$TEMP_IMAGE" "$OUTPUT" || fail "could not install the output image: $OUTPUT"
[[ ! -e "$TEMP_IMAGE" ]] || fail "output appeared while the image was being prepared: $OUTPUT"
printf 'Created %s (4 GiB raw GPT/FAT32 recovery boot disk).\n' "$OUTPUT"
printf 'Use it as DISK with DISK_FORMAT=raw and attach a separate writable INSTALL_DISK.\n'

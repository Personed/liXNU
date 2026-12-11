#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -Eeuo pipefail

ROOT_DIR="$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
PACKAGER="$ROOT_DIR/scripts/x86_64/prepare-recovery-disk.sh"
MCE_INFO_FIXTURE="$ROOT_DIR/tests/x86_64/fixtures/AppleMCEReporterDisabler/Contents/Info.plist"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "$TMP_DIR"' EXIT

fail() {
  printf 'FAIL: %s\n' "$*" >&2
  exit 1
}

for command_name in qemu-img sgdisk mformat mmd mcopy mdir mtype od stat python3; do
  command -v -- "$command_name" >/dev/null 2>&1 || fail "required test command not found: $command_name"
done
[[ -x "$PACKAGER" ]] || fail "recovery packager is missing or not executable: $PACKAGER"
[[ -s "$MCE_INFO_FIXTURE" ]] || fail "pinned AppleMCEReporterDisabler Info.plist fixture is missing: $MCE_INFO_FIXTURE"

OUTPUT_DIR="$TMP_DIR/output images"
EFI_DIR="$TMP_DIR/OpenCore fixture"
mkdir -p -- "$OUTPUT_DIR" "$EFI_DIR/BOOT" "$EFI_DIR/OC/Drivers" "$EFI_DIR/OC/Resources/Fixture" \
  "$EFI_DIR/OC/Kexts/AppleMCEReporterDisabler.kext/Contents"
printf 'synthetic EFI bootloader\n' >"$EFI_DIR/BOOT/BOOTx64.efi"
printf 'synthetic OpenCore executable\n' >"$EFI_DIR/OC/OpenCore.efi"
printf 'synthetic OpenRuntime driver\n' >"$EFI_DIR/OC/Drivers/OpenRuntime.efi"
printf 'synthetic OpenHfsPlus driver\n' >"$EFI_DIR/OC/Drivers/OpenHfsPlus.efi"
printf 'nested copied resource\n' >"$EFI_DIR/OC/Resources/Fixture/payload.bin"
cp -- "$MCE_INFO_FIXTURE" "$EFI_DIR/OC/Kexts/AppleMCEReporterDisabler.kext/Contents/Info.plist"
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

EFI_START_SECTOR=2048
EFI_PARTITION_SECTORS=6291456
GPT_SECTOR_BYTES=512
EFI_OFFSET_BYTES=$((EFI_START_SECTOR * GPT_SECTOR_BYTES))

assert_image_file() {
  local image="$1" mtools_path="$2" expected_file="$3" label="$4"
  local extracted="$TMP_DIR/extracted-$label"
  rm -f -- "$extracted"
  mcopy -i "$image@@$EFI_OFFSET_BYTES" "$mtools_path" "$extracted" >/dev/null \
    || fail "$label is missing from the generated image"
  cmp -s -- "$expected_file" "$extracted" || fail "$label changed while being copied"
}

assert_image_layout() {
  local image="$1" recovery_dir="$2" recovery_stem="$3" label="$4"
  local partition_info first_sector last_sector partition_sectors fat_sectors

  [[ "$(stat -c '%s' -- "$image")" == 4294967296 ]] || fail "$label is not exactly 4 GiB"
  sgdisk --verify "$image" >/dev/null || fail "$label GPT verification failed"
  partition_info="$(sgdisk --info=1 "$image")" || fail "$label has no EFI partition"
  grep -Fq 'Partition GUID code: C12A7328-F81F-11D2-BA4B-00A0C93EC93B' <<<"$partition_info" \
    || fail "$label EFI partition has an unexpected GPT type"
  first_sector="$(awk -F: '/^First sector:/ {print $2}' <<<"$partition_info" | awk '{print $1}')"
  last_sector="$(awk -F: '/^Last sector:/ {print $2}' <<<"$partition_info" | awk '{print $1}')"
  partition_sectors="$(awk -F: '/^Partition size:/ {print $2}' <<<"$partition_info" | awk '{print $1}')"
  [[ "$first_sector" == "$EFI_START_SECTOR" ]] || fail "$label EFI partition starts at sector $first_sector"
  [[ "$last_sector" == "$((EFI_START_SECTOR + EFI_PARTITION_SECTORS - 1))" ]] \
    || fail "$label EFI partition ends at sector $last_sector"
  [[ "$partition_sectors" == "$EFI_PARTITION_SECTORS" ]] \
    || fail "$label EFI partition has $partition_sectors sectors"

  fat_sectors="$(od -An -j "$((EFI_OFFSET_BYTES + 32))" -N4 -tu4 "$image" | tr -d '[:space:]')"
  [[ "$fat_sectors" == "$partition_sectors" ]] \
    || fail "$label FAT32 volume has $fat_sectors sectors but its GPT partition has $partition_sectors"

  assert_image_file "$image" ::/EFI/BOOT/BOOTx64.efi "$EFI_DIR/BOOT/BOOTx64.efi" "$label-bootloader"
  assert_image_file "$image" ::/EFI/OC/OpenCore.efi "$EFI_DIR/OC/OpenCore.efi" "$label-opencore"
  assert_image_file "$image" ::/EFI/OC/config.plist "$EFI_DIR/OC/config.plist" "$label-config"
  assert_image_file "$image" ::/EFI/OC/Drivers/OpenRuntime.efi "$EFI_DIR/OC/Drivers/OpenRuntime.efi" "$label-openruntime"
  assert_image_file "$image" ::/EFI/OC/Drivers/OpenHfsPlus.efi "$EFI_DIR/OC/Drivers/OpenHfsPlus.efi" "$label-openhfsplus"
  assert_image_file "$image" ::/EFI/OC/Kexts/AppleMCEReporterDisabler.kext/Contents/Info.plist \
    "$EFI_DIR/OC/Kexts/AppleMCEReporterDisabler.kext/Contents/Info.plist" "$label-amd-kext"
  assert_image_file "$image" ::/EFI/OC/Resources/Fixture/payload.bin \
    "$EFI_DIR/OC/Resources/Fixture/payload.bin" "$label-resource"
  assert_image_file "$image" "::/com.apple.recovery.boot/$recovery_stem.dmg" \
    "$recovery_dir/$recovery_stem.dmg" "$label-recovery-image"
  assert_image_file "$image" "::/com.apple.recovery.boot/$recovery_stem.chunklist" \
    "$recovery_dir/$recovery_stem.chunklist" "$label-recovery-chunklist"
}

write_recovery_pair() {
  python3 - "$1" <<'PY'
import hashlib
import struct
import sys
from pathlib import Path

stem = Path(sys.argv[1])
chunks = [b"\x00\r\n" + bytes(1024 * 1024), stem.name.encode("ascii")]
header = struct.Struct("<4sIBBBxQQQ")
entry = struct.Struct("<I32s")
records = b"".join(entry.pack(len(chunk), hashlib.sha256(chunk).digest()) for chunk in chunks)
stem.with_suffix(".dmg").write_bytes(b"".join(chunks))
# The fixture exercises chunk integrity with a placeholder RSA signature.
stem.with_suffix(".chunklist").write_bytes(
    header.pack(b"CNKL", header.size, 1, 1, 1, len(chunks), header.size,
                header.size + len(records)) + records + bytes(256)
)
PY
}

run_recovery_case() {
  local recovery_stem="$1" label="$2"
  local recovery_dir="$TMP_DIR/$label recovery fixture"
  local output="$OUTPUT_DIR/$label recovery boot.raw"
  mkdir -p -- "$recovery_dir"
  write_recovery_pair "$recovery_dir/$recovery_stem"

  if [[ "$label" == base-system ]]; then
    (
      cd -- "$ROOT_DIR"
      export CDPATH=.
      scripts/x86_64/prepare-recovery-disk.sh "$output" "$EFI_DIR" "$recovery_dir"
    ) >"$TMP_DIR/$label-packager.out" 2>&1 || {
      cat "$TMP_DIR/$label-packager.out" >&2
      fail "$label recovery image could not be packaged with CDPATH enabled and a relative script path"
    }
  else
    "$PACKAGER" "$output" "$EFI_DIR" "$recovery_dir" >"$TMP_DIR/$label-packager.out" 2>&1 || {
      cat "$TMP_DIR/$label-packager.out" >&2
      fail "$label recovery image could not be packaged"
    }
  fi
  grep -Fq "Created $output (4 GiB raw GPT/FAT32 recovery boot disk)." "$TMP_DIR/$label-packager.out" \
    || fail "$label packager output did not report the created image"
  [[ "$(stat -c '%a' -- "$output")" == 600 ]] || fail "$label recovery image is not private (mode 0600)"
  assert_image_layout "$output" "$recovery_dir" "$recovery_stem" "$label"
  [[ -z "$(find "$OUTPUT_DIR" -maxdepth 1 -name ".$(basename -- "$output").tmp.*" -print -quit)" ]] \
    || fail "$label packager left its temporary image directory behind"
}

expect_packager_failure() {
  local name="$1" expected="$2" output="$3" efi_dir="$4" recovery_dir="$5"
  local log="$TMP_DIR/$name.out"
  if "$PACKAGER" "$output" "$efi_dir" "$recovery_dir" >"$log" 2>&1; then
    fail "$name unexpectedly succeeded"
  fi
  grep -Fq -- "$expected" "$log" || {
    cat "$log" >&2
    fail "$name did not report: $expected"
  }
  [[ ! -e "$output" ]] || fail "$name left an output image behind"
  [[ -z "$(find "$OUTPUT_DIR" -maxdepth 1 -name ".$(basename -- "$output").tmp.*" -print -quit)" ]] \
    || fail "$name left its temporary image directory behind"
}

run_recovery_case BaseSystem base-system
run_recovery_case RecoveryImage recovery-image

CHANGED_RECOVERY="$TMP_DIR/changed recovery fixture"
cp -a -- "$TMP_DIR/base-system recovery fixture" "$CHANGED_RECOVERY"
printf 'X' | dd of="$CHANGED_RECOVERY/BaseSystem.dmg" bs=1 count=1 conv=notrunc status=none
expect_packager_failure changed-recovery-image 'recovery chunk 1 SHA-256 mismatch' \
  "$OUTPUT_DIR/changed-recovery.raw" "$EFI_DIR" "$CHANGED_RECOVERY"

TRUNCATED_RECOVERY="$TMP_DIR/truncated recovery chunklist fixture"
cp -a -- "$TMP_DIR/base-system recovery fixture" "$TRUNCATED_RECOVERY"
truncate -s -1 -- "$TRUNCATED_RECOVERY/BaseSystem.chunklist"
expect_packager_failure truncated-recovery-chunklist 'recovery chunklist signature is truncated or has trailing data' \
  "$OUTPUT_DIR/truncated-recovery.raw" "$EFI_DIR" "$TRUNCATED_RECOVERY"

LARGER_RECOVERY="$TMP_DIR/larger recovery fixture"
cp -a -- "$TMP_DIR/recovery-image recovery fixture" "$LARGER_RECOVERY"
printf 'X' >>"$LARGER_RECOVERY/RecoveryImage.dmg"
expect_packager_failure extra-recovery-bytes 'recovery image has data beyond the last chunk' \
  "$OUTPUT_DIR/extra-recovery-data.raw" "$EFI_DIR" "$LARGER_RECOVERY"

MISMATCHED_RECOVERY="$TMP_DIR/mismatched recovery fixture"
mkdir -p -- "$MISMATCHED_RECOVERY"
printf 'synthetic BaseSystem image\n' >"$MISMATCHED_RECOVERY/BaseSystem.dmg"
printf 'synthetic RecoveryImage chunklist\n' >"$MISMATCHED_RECOVERY/RecoveryImage.chunklist"
expect_packager_failure mismatched-recovery-pair \
  'RECOVERY_DIR must contain a matching BaseSystem or RecoveryImage .dmg/.chunklist pair' \
  "$OUTPUT_DIR/mismatched.raw" "$EFI_DIR" "$MISMATCHED_RECOVERY"

INCOMPLETE_EFI="$TMP_DIR/incomplete OpenCore fixture"
cp -a -- "$EFI_DIR" "$INCOMPLETE_EFI"
rm -f -- "$INCOMPLETE_EFI/OC/Drivers/OpenRuntime.efi"
expect_packager_failure missing-opencore-file 'required OpenCore file is missing or empty:' \
  "$OUTPUT_DIR/missing-opencore.raw" "$INCOMPLETE_EFI" "$TMP_DIR/base-system recovery fixture"

MISSING_HFS_EFI="$TMP_DIR/missing OpenHfsPlus fixture"
cp -a -- "$EFI_DIR" "$MISSING_HFS_EFI"
rm -f -- "$MISSING_HFS_EFI/OC/Drivers/OpenHfsPlus.efi"
expect_packager_failure missing-openhfsplus 'required OpenCore HFS+ driver is missing' \
  "$OUTPUT_DIR/missing-openhfsplus.raw" "$MISSING_HFS_EFI" "$TMP_DIR/base-system recovery fixture"

MISMATCHED_HFS_EFI="$TMP_DIR/mismatched enabled HFS+ driver fixture"
cp -a -- "$EFI_DIR" "$MISMATCHED_HFS_EFI"
rm -f -- "$MISMATCHED_HFS_EFI/OC/Drivers/OpenHfsPlus.efi"
printf 'synthetic inactive HfsPlus driver\n' >"$MISMATCHED_HFS_EFI/OC/Drivers/HfsPlus.efi"
expect_packager_failure mismatched-enabled-hfsplus \
  'enabled HFS+ driver is missing from EFI tree: OpenHfsPlus.efi' \
  "$OUTPUT_DIR/mismatched-hfsplus.raw" "$MISMATCHED_HFS_EFI" "$TMP_DIR/base-system recovery fixture"

MISSING_MCE_EFI="$TMP_DIR/missing AppleMCEReporterDisabler fixture"
cp -a -- "$EFI_DIR" "$MISSING_MCE_EFI"
rm -rf -- "$MISSING_MCE_EFI/OC/Kexts/AppleMCEReporterDisabler.kext"
expect_packager_failure missing-applemce-reporter-disabler \
  'required AMD kext is missing or empty: AppleMCEReporterDisabler.kext' \
  "$OUTPUT_DIR/missing-applemce.raw" "$MISSING_MCE_EFI" "$TMP_DIR/base-system recovery fixture"

DISABLED_MCE_EFI="$TMP_DIR/disabled AppleMCEReporterDisabler fixture"
cp -a -- "$EFI_DIR" "$DISABLED_MCE_EFI"
python3 - "$DISABLED_MCE_EFI/OC/config.plist" <<'PY'
import plistlib
import sys

path = sys.argv[1]
with open(path, "rb") as source:
    config = plistlib.load(source)
config["Kernel"]["Add"][0]["Enabled"] = False
with open(path, "wb") as output:
    plistlib.dump(config, output)
PY
expect_packager_failure disabled-applemce-reporter-disabler \
  'AppleMCEReporterDisabler.kext must be enabled in config.plist' \
  "$OUTPUT_DIR/disabled-applemce.raw" "$DISABLED_MCE_EFI" "$TMP_DIR/base-system recovery fixture"

ALTERED_MCE_INFO_EFI="$TMP_DIR/altered AppleMCEReporterDisabler Info plist fixture"
cp -a -- "$EFI_DIR" "$ALTERED_MCE_INFO_EFI"
python3 - "$ALTERED_MCE_INFO_EFI/OC/Kexts/AppleMCEReporterDisabler.kext/Contents/Info.plist" <<'PY'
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
expect_packager_failure altered-applemce-info-plist \
  'AppleMCEReporterDisabler.kext Contents/Info.plist SHA-256 does not match the pinned source' \
  "$OUTPUT_DIR/altered-applemce-info.raw" "$ALTERED_MCE_INFO_EFI" "$TMP_DIR/base-system recovery fixture"

EXISTING_OUTPUT="$OUTPUT_DIR/preserve existing image.raw"
printf 'do not overwrite this file\n' >"$EXISTING_OUTPUT"
if "$PACKAGER" "$EXISTING_OUTPUT" "$EFI_DIR" "$TMP_DIR/base-system recovery fixture" \
  >"$TMP_DIR/existing-output.out" 2>&1; then
  fail 'packager overwrote an existing output image'
fi
grep -Fq 'output already exists:' "$TMP_DIR/existing-output.out" || fail 'existing output was not rejected'
[[ "$(<"$EXISTING_OUTPUT")" == 'do not overwrite this file' ]] || fail 'existing output contents changed'

printf 'PASS: recovery packager GPT/FAT32 bounds, OpenCore and recovery file copies, and failure cases\n'

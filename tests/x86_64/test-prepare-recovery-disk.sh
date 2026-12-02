#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -Eeuo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
PACKER="$ROOT_DIR/scripts/x86_64/prepare-recovery-disk.sh"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "$TMP_DIR"' EXIT

fail() {
  printf 'FAIL: %s\n' "$*" >&2
  exit 1
}

for command_name in qemu-img sgdisk mformat mmd mcopy mdir python3; do
  command -v -- "$command_name" >/dev/null 2>&1 || fail "required command not found: $command_name"
done
[[ -x "$PACKER" ]] || fail "recovery disk packer is missing or not executable: $PACKER"

EFI_DIR="$TMP_DIR/EFI fixture, with spaces"
RECOVERY_DIR="$TMP_DIR/Recovery fixture"
OUTPUT="$TMP_DIR/Tahoe recovery, test.raw"
mkdir -p -- "$EFI_DIR/BOOT" "$EFI_DIR/OC/Drivers" "$EFI_DIR/OC/Resources/Audio" "$RECOVERY_DIR"
printf 'EFI bootloader fixture\n' >"$EFI_DIR/BOOT/BOOTx64.efi"
printf 'OpenCore executable fixture\n' >"$EFI_DIR/OC/OpenCore.efi"
printf 'configured plist fixture\n' >"$EFI_DIR/OC/config.plist"
printf 'runtime driver fixture\n' >"$EFI_DIR/OC/Drivers/OpenRuntime.efi"
printf 'nested recursive-copy fixture\n' >"$EFI_DIR/OC/Resources/Audio/AudioDxe.efi"
printf 'small Recovery disk image fixture\n' >"$RECOVERY_DIR/BaseSystem.dmg"
printf 'matching chunklist fixture\n' >"$RECOVERY_DIR/BaseSystem.chunklist"

"$PACKER" "$OUTPUT" "$EFI_DIR" "$RECOVERY_DIR" >"$TMP_DIR/packer.out" || {
  cat "$TMP_DIR/packer.out" >&2
  fail 'recovery disk packer failed for valid fixtures'
}
[[ -s "$OUTPUT" ]] || fail 'packer did not create its output image'
[[ "$(stat -c '%s' -- "$OUTPUT")" == 4294967296 ]] || fail 'output image is not exactly 4 GiB'
sgdisk --verify "$OUTPUT" >/dev/null || fail 'generated GPT did not validate'
PARTITION_INFO="$(sgdisk --info=1 "$OUTPUT")"
grep -Eq '^First sector:[[:space:]]+2048([[:space:]]|$)' <<<"$PARTITION_INFO" \
  || fail 'EFI partition does not start at sector 2048'
grep -Eq '^Last sector:[[:space:]]+6293503([[:space:]]|$)' <<<"$PARTITION_INFO" \
  || fail 'EFI partition does not end at the expected 3 GiB boundary'

python3 - "$OUTPUT" <<'PY'
from pathlib import Path
import struct
import sys

image = Path(sys.argv[1])
partition_offset = 2048 * 512
with image.open("rb") as stream:
    stream.seek(partition_offset)
    boot_sector = stream.read(512)

assert len(boot_sector) == 512
assert boot_sector[510:512] == b"\x55\xaa", "FAT boot-sector signature is missing"
assert boot_sector[82:90] == b"FAT32   ", "EFI volume is not marked FAT32"
total_sectors = struct.unpack_from("<I", boot_sector, 32)[0]
assert total_sectors == 6_291_456, (
    f"FAT32 volume spans {total_sectors} sectors, expected the GPT EFI extent"
)
print("FAT32 size matches the GPT EFI partition")
PY

MTOOLS_DRIVE="$OUTPUT@@1048576"
for item in \
  'EFI/BOOT/BOOTx64.efi' \
  'EFI/OC/OpenCore.efi' \
  'EFI/OC/config.plist' \
  'EFI/OC/Drivers/OpenRuntime.efi' \
  'EFI/OC/Resources/Audio/AudioDxe.efi' \
  'com.apple.recovery.boot/BaseSystem.dmg' \
  'com.apple.recovery.boot/BaseSystem.chunklist'; do
  mdir -i "$MTOOLS_DRIVE" "::/$item" >/dev/null || fail "generated image is missing $item"
done
mcopy -i "$MTOOLS_DRIVE" ::/EFI/BOOT/BOOTx64.efi "$TMP_DIR/copied-BOOTx64.efi" \
  || fail 'could not read the copied EFI bootloader back from the image'
mcopy -i "$MTOOLS_DRIVE" ::/EFI/OC/Resources/Audio/AudioDxe.efi "$TMP_DIR/copied-AudioDxe.efi" \
  || fail 'could not read a nested OpenCore file back from the image'
mcopy -i "$MTOOLS_DRIVE" ::/com.apple.recovery.boot/BaseSystem.dmg "$TMP_DIR/copied-BaseSystem.dmg" \
  || fail 'could not read the Recovery image back from the image'
cmp -s -- "$EFI_DIR/BOOT/BOOTx64.efi" "$TMP_DIR/copied-BOOTx64.efi" \
  || fail 'copied EFI bootloader contents differ from the fixture'
cmp -s -- "$EFI_DIR/OC/Resources/Audio/AudioDxe.efi" "$TMP_DIR/copied-AudioDxe.efi" \
  || fail 'recursive OpenCore copy contents differ from the fixture'
cmp -s -- "$RECOVERY_DIR/BaseSystem.dmg" "$TMP_DIR/copied-BaseSystem.dmg" \
  || fail 'copied Recovery image contents differ from the fixture'

EXISTING_OUTPUT="$TMP_DIR/do-not-overwrite.raw"
printf 'existing output sentinel\n' >"$EXISTING_OUTPUT"
if "$PACKER" "$EXISTING_OUTPUT" "$EFI_DIR" "$RECOVERY_DIR" >"$TMP_DIR/existing.out" 2>&1; then
  fail 'packer unexpectedly replaced an existing output'
fi
grep -Fq 'output already exists' "$TMP_DIR/existing.out" || fail 'existing output refusal was not reported'
[[ "$(<"$EXISTING_OUTPUT")" == 'existing output sentinel' ]] || fail 'existing output contents changed'

printf 'PASS: recovery GPT bounds, FAT32 extent, and copied EFI/Recovery files\n'

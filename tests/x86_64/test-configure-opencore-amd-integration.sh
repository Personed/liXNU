#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -Eeuo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
GENERATOR="$ROOT_DIR/scripts/x86_64/configure_opencore_amd.py"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "$TMP_DIR"' EXIT

OPENCORE_ZIP="$TMP_DIR/OpenCore-1.0.8-RELEASE.zip"
PATCHES="$TMP_DIR/AMD_Vanilla-patches.plist"
EFI_DIR="$TMP_DIR/EFI"
RELEASE_DIR="$TMP_DIR/release"
mkdir -p "$EFI_DIR/OC" "$RELEASE_DIR"

curl -fL --retry 2 -o "$OPENCORE_ZIP" \
  https://github.com/acidanthera/OpenCorePkg/releases/download/1.0.8/OpenCore-1.0.8-RELEASE.zip
printf '%s  %s\n' \
  2011e8b7216ecb2645d97ea710df965947edd406846e92050b9bc4190be6d27b \
  "$OPENCORE_ZIP" | sha256sum --check --strict
unzip -oq "$OPENCORE_ZIP" 'X64/EFI/OC/*' 'Utilities/ocvalidate/ocvalidate.linux' -d "$RELEASE_DIR"
unzip -p "$OPENCORE_ZIP" Docs/Sample.plist >"$TMP_DIR/Sample.plist"
cp -a "$RELEASE_DIR/X64/EFI/OC/." "$EFI_DIR/OC/"

curl -fL --retry 2 -o "$PATCHES" \
  https://raw.githubusercontent.com/AMD-OSX/AMD_Vanilla/eaf52ef292abf4ebec899df6d48626569ba50cc6/patches.plist
cat >"$TMP_DIR/smbios.json" <<'JSON'
{
  "SystemSerialNumber": "C07TEST00001",
  "MLB": "C07TEST0000000001",
  "SystemUUID": "b598c402-31f6-4e9d-8db7-6f6df19c3566",
  "ROM": "020000000001"
}
JSON
chmod 600 "$TMP_DIR/smbios.json"

CONFIG="$EFI_DIR/OC/config.plist"
OCVALIDATE="$RELEASE_DIR/Utilities/ocvalidate/ocvalidate.linux"
python3 "$GENERATOR" \
  --sample "$TMP_DIR/Sample.plist" \
  --amd-patches "$PATCHES" \
  --smbios-json "$TMP_DIR/smbios.json" \
  --output "$CONFIG" \
  --vcpus 4 >"$TMP_DIR/generator.log"
if grep -Fq 'C07TEST00001' "$TMP_DIR/generator.log"; then
  printf 'FAIL: generator printed an SMBIOS serial value\n' >&2
  exit 1
fi
"$OCVALIDATE" "$CONFIG"
python3 - "$CONFIG" <<'PY'
import os
import plistlib
import stat
import sys

config = plistlib.load(open(sys.argv[1], "rb"))
patches = config["Kernel"]["Patch"]
core = next(p for p in patches if "Force cpuid_cores_per_package" in p["Comment"])
assert len(patches) == 15, f"expected 15 Darwin 25 patches, got {len(patches)}"
assert core["Replace"] == bytes.fromhex("ba04000000"), core["Replace"].hex()
assert config["Kernel"]["Quirks"]["ProvideCurrentCpuInfo"] is True
assert config["PlatformInfo"]["Generic"]["SystemProductName"] == "MacPro7,1"
assert next(d["Path"] for d in config["UEFI"]["Drivers"] if d["Enabled"] and "HfsPlus" in d["Path"]) == "OpenHfsPlus.efi"
assert stat.S_IMODE(os.stat(sys.argv[1]).st_mode) == 0o600
PY

python3 "$GENERATOR" \
  --sample "$TMP_DIR/Sample.plist" \
  --amd-patches "$PATCHES" \
  --smbios-json "$TMP_DIR/smbios.json" \
  --output "$CONFIG" \
  --vcpus 6 \
  --enable-zen4-iopci \
  --force >"$TMP_DIR/generator.log"
if grep -Fq 'C07TEST00001' "$TMP_DIR/generator.log"; then
  printf 'FAIL: generator printed an SMBIOS serial value\n' >&2
  exit 1
fi
"$OCVALIDATE" "$CONFIG"
python3 - "$CONFIG" <<'PY'
import plistlib
import sys

config = plistlib.load(open(sys.argv[1], "rb"))
patches = config["Kernel"]["Patch"]
core = next(p for p in patches if "Force cpuid_cores_per_package" in p["Comment"])
iopci = next(p for p in patches if "IOPCIIsHotplugPort" in p["Comment"])
assert len(patches) == 16, f"expected 16 patches with Zen 4 IOPCI, got {len(patches)}"
assert core["Replace"] == bytes.fromhex("ba06000000"), core["Replace"].hex()
assert iopci["Enabled"] is True
PY

printf 'PASS: pinned OpenCore/AMD_Vanilla config generation and ocvalidate for baseline and Zen 4 profiles\n'

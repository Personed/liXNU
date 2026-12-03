#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -Eeuo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
GENERATOR="$ROOT_DIR/scripts/x86_64/configure_opencore_amd.py"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "$TMP_DIR"' EXIT

OPENCORE_ZIP="$TMP_DIR/OpenCore-1.0.8-RELEASE.zip"
PATCHES="$TMP_DIR/AMD_Vanilla-patches.plist"
MCE_REPORTER_ZIP="$TMP_DIR/AppleMCEReporterDisabler-v1.0.0.zip"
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

curl -fL --retry 2 -o "$MCE_REPORTER_ZIP" \
  https://raw.githubusercontent.com/dortania/OpenCore-Legacy-Patcher/b36abba19ce8494ae0e3e036df23b960ed61e56c/payloads/Kexts/Misc/AppleMCEReporterDisabler-v1.0.0.zip
printf '%s  %s\n' \
  79fb8659a4e8776fb3c8706d3e54e6f212579fb863d3823241ba0eca8ecb2a78 \
  "$MCE_REPORTER_ZIP" | sha256sum --check --strict
mkdir -p "$EFI_DIR/OC/Kexts"
unzip -oq "$MCE_REPORTER_ZIP" 'AppleMCEReporterDisabler.kext/*' -d "$EFI_DIR/OC/Kexts"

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
reporter = next(k for k in config["Kernel"]["Add"] if k["BundlePath"] == "AppleMCEReporterDisabler.kext")
assert reporter["Enabled"] is True
assert config["PlatformInfo"]["Generic"]["SystemProductName"] == "MacPro7,1"
assert next(d["Path"] for d in config["UEFI"]["Drivers"] if d["Enabled"] and "HfsPlus" in d["Path"]) == "OpenHfsPlus.efi"
apple_nvram_guid = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
assert config["NVRAM"]["Add"][apple_nvram_guid]["prev-lang:kbd"] == b""
assert "prev-lang:kbd" not in config["NVRAM"]["Delete"][apple_nvram_guid]
with open(os.path.join(os.path.dirname(sys.argv[1]), "Kexts", "AppleMCEReporterDisabler.kext", "Contents", "Info.plist"), "rb") as source:
    reporter_bundle = plistlib.load(source)
assert reporter_bundle["CFBundleIdentifier"] == "org.xlnc.disabler.MCEReporter"
assert reporter_bundle["CFBundleVersion"] == "1.2"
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

printf 'PASS: pinned OpenCore/AMD_Vanilla/AppleMCEReporterDisabler config generation and ocvalidate for baseline and Zen 4 profiles\n'

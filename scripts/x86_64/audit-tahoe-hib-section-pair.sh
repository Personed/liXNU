#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
export LC_ALL=C

if [[ $# != 1 ]]; then
	echo "Usage: $0 REPORT.json" >&2
	exit 2
fi

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo_root=$(cd -- "$script_dir/../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/tahoe-hib-pair.XXXXXXXX")
image="$work/KDK.dmg"
mount="$work/mount"
mounted=false

cleanup() {
	local status=$?
	if "$mounted"; then
		if ! /usr/bin/hdiutil detach "$mount" >/dev/null &&
		    ! /usr/bin/hdiutil detach -force "$mount" >/dev/null; then
			echo "Could not detach the temporary KDK image" >&2
			status=1
		fi
	fi
	rm -rf -- "$work" || status=1
	exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# Download and authenticate the pinned OTA before extracting its BootKC.
python3 - "$repo_root" "$work" <<'PY'
from pathlib import Path
import runpy
import sys
import zipfile

repo = Path(sys.argv[1])
work = Path(sys.argv[2])
audit = runpy.run_path(str(repo / "scripts/x86_64/audit-tahoe-ota.py"))
archive = work / "intel-ota.zip"
audit["download"](archive)
report = {}
audit["inspect"](archive, report)
if report.get("source_digest_verified") is not True:
    raise SystemExit("pinned OTA digest verification did not complete")
member = audit["BOOT_MEMBER"]
expected_bytes = audit["BOOT_MEMBER_BYTES"]
output = work / "BootKernelExtensions.kc"
with zipfile.ZipFile(archive) as source:
    info = source.getinfo(member)
    if info.file_size != expected_bytes:
        raise SystemExit("pinned BootKC size does not match the OTA audit")
    with source.open(info) as reader, output.open("wb") as writer:
        while chunk := reader.read(1 << 20):
            writer.write(chunk)
if output.stat().st_size != expected_bytes:
    raise SystemExit("extracted BootKC size does not match its pinned size")
PY

# Download the pinned KDK, verify its full image digest, and mount it read-only.
/usr/bin/curl --fail --silent --show-error --location --retry 3 \
	--proto '=https' --proto-redir '=https' --max-filesize 1181028172 \
	'https://github.com/dortania/KdkSupportPkg/releases/download/25G342/Kernel_Debug_Kit_26.7.3_build_25G342.dmg' \
	-o "$image"
test "$(/usr/bin/stat -f %z "$image")" -eq 1181028172
printf '%s  %s\n' '219f27c7e039b6ab3426496e0d5852d55a31d00b3d3984d855cba04377c5dba0' "$image" |
	/usr/bin/shasum -a 256 -c -

mkdir "$mount"
/usr/bin/hdiutil attach -readonly -nobrowse -mountpoint "$mount" "$image" >/dev/null
mounted=true
pkg="$mount/KernelDebugKit.pkg"
if [[ ! -f "$pkg" ]]; then
	pkg="$mount/Kernel Debug Kit/KernelDebugKit.pkg"
fi
test -f "$pkg"
test ! -L "$pkg"
signature=$(/usr/sbin/pkgutil --check-signature "$pkg")
printf '%s\n' "$signature"
grep -Eq '^[[:space:]]*Status: signed Apple Software[[:space:]]*$' <<<"$signature"
grep -Eq '^[[:space:]]*1\.[[:space:]]+Software Update[[:space:]]*$' <<<"$signature"
grep -Eq '^[[:space:]]*2\.[[:space:]]+Apple Software Update Certification Authority[[:space:]]*$' <<<"$signature"
grep -Eq '^[[:space:]]*3\.[[:space:]]+Apple Root CA[[:space:]]*$' <<<"$signature"

/usr/sbin/pkgutil --expand-full "$pkg" "$work/expanded"
/usr/bin/hdiutil detach "$mount" >/dev/null
mounted=false
kdk_kernel="$work/expanded/KDK.pkg/Payload/System/Library/Kernels/kernel.development"
test -f "$kdk_kernel"
test ! -L "$kdk_kernel"

python3 "$script_dir/audit-tahoe-hib-section-pair.py" \
	--bootkc "$work/BootKernelExtensions.kc" \
	--kdk-kernel "$kdk_kernel" \
	--report "$1"

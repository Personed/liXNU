#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -Eeuo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
CREATE_DISK="$ROOT_DIR/scripts/x86_64/create-install-disk.sh"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "$TMP_DIR"' EXIT

FAKE_BIN="$TMP_DIR/bin"
mkdir -p "$FAKE_BIN" "$TMP_DIR/vm"
cat >"$FAKE_BIN/qemu-img" <<'FAKE_QEMU_IMG'
#!/usr/bin/env bash
set -Eeuo pipefail
[[ $# -eq 6 && $1 == create && $2 == -q && $3 == -f && $4 == qcow2 ]] || exit 91
printf '%s %s\n' "$5" "$6" >>"$FAKE_QEMU_IMG_LOG"
printf 'fake qcow2 %s\n' "$6" >"$5"
if [[ -n "${FAKE_RACE_TARGET:-}" ]]; then
  printf 'concurrent writer data\n' >"$FAKE_RACE_TARGET"
fi
FAKE_QEMU_IMG
chmod +x "$FAKE_BIN/qemu-img"

FAKE_QEMU_IMG_LOG="$TMP_DIR/qemu-img.log"
export FAKE_QEMU_IMG_LOG
PATH="$FAKE_BIN:$PATH"
export PATH

target="$TMP_DIR/vm/tahoe-install.qcow2"
"$CREATE_DISK" "$target" 100 >"$TMP_DIR/create.log"
[[ "$(cat "$target")" == 'fake qcow2 100G' ]] \
  || { printf 'FAIL: helper did not create the requested qcow2 size\n' >&2; exit 1; }
[[ "$(stat -c '%a' "$target")" == 600 ]] \
  || { printf 'FAIL: install disk is not mode 0600\n' >&2; exit 1; }
[[ "$(wc -l <"$FAKE_QEMU_IMG_LOG")" == 1 ]] \
  || { printf 'FAIL: expected exactly one qemu-img invocation\n' >&2; exit 1; }
if find "$TMP_DIR/vm" -maxdepth 1 -name '.tahoe-install.qcow2.tmp.*' -print -quit | grep -q .; then
  printf 'FAIL: helper left a temporary directory behind\n' >&2
  exit 1
fi

printf 'preserve this install disk\n' >"$target"
if "$CREATE_DISK" "$target" 100 >"$TMP_DIR/existing.log" 2>&1; then
  printf 'FAIL: helper accepted an existing install disk\n' >&2
  exit 1
fi
[[ "$(cat "$target")" == 'preserve this install disk' ]] \
  || { printf 'FAIL: existing install disk contents changed\n' >&2; exit 1; }
[[ "$(wc -l <"$FAKE_QEMU_IMG_LOG")" == 1 ]] \
  || { printf 'FAIL: qemu-img ran for an existing install disk\n' >&2; exit 1; }

dangling="$TMP_DIR/vm/dangling.qcow2"
ln -s absent-target "$dangling"
if "$CREATE_DISK" "$dangling" 100 >"$TMP_DIR/dangling.log" 2>&1; then
  printf 'FAIL: helper accepted a dangling symlink destination\n' >&2
  exit 1
fi
[[ -L "$dangling" && "$(readlink -- "$dangling")" == absent-target ]] \
  || { printf 'FAIL: helper changed a dangling symlink destination\n' >&2; exit 1; }

race_target="$TMP_DIR/vm/concurrent.qcow2"
if FAKE_RACE_TARGET="$race_target" "$CREATE_DISK" "$race_target" 100 >"$TMP_DIR/race.log" 2>&1; then
  printf 'FAIL: helper replaced a destination created concurrently\n' >&2
  exit 1
fi
[[ "$(cat "$race_target")" == 'concurrent writer data' ]] \
  || { printf 'FAIL: concurrent destination contents changed\n' >&2; exit 1; }
[[ "$(wc -l <"$FAKE_QEMU_IMG_LOG")" == 2 ]] \
  || { printf 'FAIL: race test did not reach atomic no-clobber publication\n' >&2; exit 1; }

if "$CREATE_DISK" "$TMP_DIR/vm/invalid.qcow2" 0 >"$TMP_DIR/invalid.log" 2>&1; then
  printf 'FAIL: helper accepted a zero-sized install disk\n' >&2
  exit 1
fi
[[ "$(wc -l <"$FAKE_QEMU_IMG_LOG")" == 2 ]] \
  || { printf 'FAIL: qemu-img ran for an invalid size\n' >&2; exit 1; }

printf 'PASS: install disk creation is private and does not overwrite files, symlinks, or concurrent destinations\n'

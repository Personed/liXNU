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
  if [[ -n "${FAKE_RACE_SYMLINK_TARGET:-}" ]]; then
    ln -s -- "$FAKE_RACE_SYMLINK_TARGET" "$FAKE_RACE_TARGET"
  else
    printf 'concurrent writer data\n' >"$FAKE_RACE_TARGET"
  fi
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

symlink_race_target="$TMP_DIR/vm/concurrent-symlink.qcow2"
symlink_race_directory="$TMP_DIR/vm/concurrent-symlink-target"
mkdir "$symlink_race_directory"
if FAKE_RACE_TARGET="$symlink_race_target" \
  FAKE_RACE_SYMLINK_TARGET="$symlink_race_directory" \
  "$CREATE_DISK" "$symlink_race_target" 100 >"$TMP_DIR/symlink-race.log" 2>&1; then
  printf 'FAIL: helper treated a concurrent symlink-to-directory as its destination\n' >&2
  exit 1
fi
[[ -L "$symlink_race_target" && "$(readlink -- "$symlink_race_target")" == "$symlink_race_directory" ]] \
  || { printf 'FAIL: concurrent symlink destination changed\n' >&2; exit 1; }
[[ -z "$(find "$symlink_race_directory" -mindepth 1 -print -quit)" ]] \
  || { printf 'FAIL: helper published the install disk inside a concurrent symlink target\n' >&2; exit 1; }
[[ "$(wc -l <"$FAKE_QEMU_IMG_LOG")" == 3 ]] \
  || { printf 'FAIL: symlink race test did not reach atomic no-clobber publication\n' >&2; exit 1; }

if "$CREATE_DISK" "$TMP_DIR/vm/invalid.qcow2" 0 >"$TMP_DIR/invalid.log" 2>&1; then
  printf 'FAIL: helper accepted a zero-sized install disk\n' >&2
  exit 1
fi
[[ "$(wc -l <"$FAKE_QEMU_IMG_LOG")" == 3 ]] \
  || { printf 'FAIL: qemu-img ran for an invalid size\n' >&2; exit 1; }

cdpath_work="$TMP_DIR/cdpath-work"
cdpath_search="$TMP_DIR/cdpath-search"
mkdir -p "$cdpath_work/relative-vm" "$cdpath_search/relative-vm"
(
  cd -- "$cdpath_work"
  CDPATH="$cdpath_search" "$CREATE_DISK" relative-vm/cdpath.qcow2 100 >"$TMP_DIR/cdpath.log"
)
[[ -f "$cdpath_work/relative-vm/cdpath.qcow2" ]] \
  || { printf 'FAIL: CDPATH redirected the relative output directory\n' >&2; exit 1; }
[[ ! -e "$cdpath_search/relative-vm/cdpath.qcow2" ]] \
  || { printf 'FAIL: helper created the install disk under CDPATH\n' >&2; exit 1; }
[[ "$(wc -l <"$FAKE_QEMU_IMG_LOG")" == 4 ]] \
  || { printf 'FAIL: CDPATH test did not create exactly one install disk\n' >&2; exit 1; }

printf 'PASS: private install disk creation rejects existing and concurrent file or symlink destinations\n'

#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

REPO=$(cd "$(dirname "$0")/../.." && pwd)
HELPER="$REPO/scripts/download-apt-packages-retry.sh"
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/bin" "$STAGE/succeeds-after-retries" "$STAGE/exhausts-retries"

cat > "$STAGE/bin/apt-get" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
count=0
if [ -f "$APT_CALLS_FILE" ]; then
  count=$(<"$APT_CALLS_FILE")
fi
count=$((count + 1))
printf '%s\n' "$count" > "$APT_CALLS_FILE"
printf '%s\n' "$@" > "$APT_LAST_ARGS_FILE"
if [ "$count" -gt 1 ] && [ -e downloaded-package.deb ]; then
  echo "previously downloaded package was not cleared before retry" >&2
  exit 99
fi
if [ "$count" -le "$APT_FAIL_COUNT" ]; then
  : > downloaded-package.deb
  : > "partial-$count.deb.partial"
  exit 100
fi
: > downloaded-package.deb
EOF
cat > "$STAGE/bin/sleep" <<'EOF'
#!/usr/bin/env bash
exit 0
EOF
chmod +x "$STAGE/bin/apt-get" "$STAGE/bin/sleep"

export PATH="$STAGE/bin:$PATH"
export KERNEL_APT_SNAPSHOT=20261126T000000Z
export APT_CALLS_FILE="$STAGE/calls"
export APT_LAST_ARGS_FILE="$STAGE/last-args"
export APT_FAIL_COUNT=2

cd "$STAGE/succeeds-after-retries"
bash "$HELPER" linux-image-unsigned-7.0.0-44-generic=7.0.0-44.44~24.04.1 \
  linux-modules-7.0.0-44-generic=7.0.0-44.44~24.04.1
test "$(<"$APT_CALLS_FILE")" -eq 3
test -f downloaded-package.deb
test ! -e partial-1.deb.partial
test ! -e partial-2.deb.partial
grep -Fx -- '--snapshot=20261126T000000Z' "$APT_LAST_ARGS_FILE" >/dev/null
grep -Fx -- 'Acquire::Retries=3' "$APT_LAST_ARGS_FILE" >/dev/null
grep -Fx -- 'download' "$APT_LAST_ARGS_FILE" >/dev/null
grep -Fx -- 'linux-image-unsigned-7.0.0-44-generic=7.0.0-44.44~24.04.1' "$APT_LAST_ARGS_FILE" >/dev/null
grep -Fx -- 'linux-modules-7.0.0-44-generic=7.0.0-44.44~24.04.1' "$APT_LAST_ARGS_FILE" >/dev/null

rm -f -- "$APT_CALLS_FILE" "$APT_LAST_ARGS_FILE"
export APT_FAIL_COUNT=4
cd "$STAGE/exhausts-retries"
if bash "$HELPER" package-a=1 package-b=2; then
  echo "pinned package download unexpectedly succeeded" >&2
  exit 1
fi
test "$(<"$APT_CALLS_FILE")" -eq 4
if compgen -G '*.deb*' >/dev/null; then
  echo "failed package download left partial archives behind" >&2
  exit 1
fi

mkdir "$STAGE/uses-existing-files"
cd "$STAGE/uses-existing-files"
printf '%s\n' 'previous download' > keep.deb
printf '%s\n' 'previous partial' > keep.deb.partial
rm -f -- "$APT_CALLS_FILE"
status=0
bash "$HELPER" package-a=1 || status=$?
test "$status" -eq 2
test ! -e "$APT_CALLS_FILE"
test "$(<keep.deb)" = 'previous download'
test "$(<keep.deb.partial)" = 'previous partial'

mkdir "$STAGE/locked-staging"
(
  cd "$STAGE/locked-staging"
  exec 9<.
  flock -n 9
  status=0
  bash "$HELPER" package-a=1 || status=$?
  test "$status" -eq 2
  test ! -e "$APT_CALLS_FILE"
)
echo "pinned APT package download retry fixtures passed"

#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if [ -z "${KERNEL_APT_SNAPSHOT:-}" ]; then
  echo "KERNEL_APT_SNAPSHOT must identify the pinned package snapshot" >&2
  exit 2
fi
if [ "$#" -eq 0 ]; then
  echo "usage: $0 package[=version] ..." >&2
  exit 2
fi

# Lock the directory before checking or cleaning up any package files.
exec {staging_lock}<.
if ! flock -n "$staging_lock"; then
  echo "Cannot lock the APT staging directory: $PWD" >&2
  exit 2
fi

if compgen -G '*.deb' >/dev/null || compgen -G '*.deb.partial' >/dev/null; then
  echo "APT staging directory already contains package downloads: $PWD" >&2
  exit 2
fi

apt_opts=(
  -o Acquire::Retries=3
  -o Acquire::http::Timeout=30
  -o Acquire::https::Timeout=30
  --snapshot="$KERNEL_APT_SNAPSHOT"
)
downloaded=0
for attempt in 1 2 3 4; do
  rm -f -- ./*.deb ./*.deb.partial
  echo "Downloading pinned APT packages (attempt $attempt/4)"
  if apt-get "${apt_opts[@]}" download "$@"; then
    downloaded=1
    break
  fi
  if [ "$attempt" -lt 4 ]; then
    delay=$((attempt * 15))
    echo "Snapshot package download failed; retrying in ${delay}s" >&2
    sleep "$delay"
  fi
done

if [ "$downloaded" -ne 1 ]; then
  rm -f -- ./*.deb ./*.deb.partial
  echo "Unable to download pinned APT packages from snapshot $KERNEL_APT_SNAPSHOT after 4 attempts" >&2
  exit 1
fi

#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Retry an APT index refresh while a hosted Ubuntu mirror or CDN is synchronizing.
# Translation indexes are unnecessary for package installation and have also been
# observed out of sync with the signed package indexes during mirror publication.
set -eu

xnulinux_apt_attempt=1
xnulinux_apt_max_attempts=5
xnulinux_apt_delay_seconds=10

while [ "$xnulinux_apt_attempt" -le "$xnulinux_apt_max_attempts" ]; do
  if sudo apt-get -o Acquire::Languages=none update -qq; then
    exit 0
  fi

  if [ "$xnulinux_apt_attempt" -eq "$xnulinux_apt_max_attempts" ]; then
    echo "APT index refresh failed after $xnulinux_apt_max_attempts attempts." >&2
    exit 1
  fi

  echo "APT index refresh failed on attempt $xnulinux_apt_attempt/$xnulinux_apt_max_attempts; retrying after ${xnulinux_apt_delay_seconds}s for mirror synchronization." >&2
  sleep "$xnulinux_apt_delay_seconds"
  xnulinux_apt_delay_seconds=$((xnulinux_apt_delay_seconds * 2))
  xnulinux_apt_attempt=$((xnulinux_apt_attempt + 1))
done

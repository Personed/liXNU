#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Disable the hosted runner's transient third-party Microsoft APT feed for one ephemeral CI job.
# Also bypass the runner-selected Ubuntu mirror when it is represented by the local mirror list;
# repeated hosted runners have had unreachable mirror nodes. The needed packages still come from
# Ubuntu's signed archive indexes, and this does not change persistent hosts.
set -eu
ubuntu_archive=http://archive.ubuntu.com/ubuntu
if [ "$(dpkg --print-architecture 2>/dev/null || echo unknown)" != amd64 ]; then
  ubuntu_archive=http://ports.ubuntu.com/ubuntu-ports
fi
for source in /etc/apt/sources.list.d/*.list /etc/apt/sources.list.d/*.sources; do
  [ -e "$source" ] || continue
  if grep -q 'packages\.microsoft\.com' "$source"; then
    sudo mv "$source" "$source.xnulinux-disabled"
  fi
  if [ -e "$source" ] && grep -q 'mirror+file:/etc/apt/apt-mirrors.txt' "$source"; then
    sudo sed -i "s#mirror+file:/etc/apt/apt-mirrors.txt#$ubuntu_archive#g" "$source"
  fi
done

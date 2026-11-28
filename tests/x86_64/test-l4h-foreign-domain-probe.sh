#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
pin=69c0a8d24d2c0e6d830ff515b79f71c28baac9a9
src=${L4H_SRC:-}
if [ -z "$src" ]; then
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  git clone -q --filter=blob:none --no-checkout https://github.com/losfair/l4h "$tmp/l4h"
  git -C "$tmp/l4h" sparse-checkout init --cone >/dev/null
  git -C "$tmp/l4h" sparse-checkout set DESIGN.md include/l4h guest/linux/arch/l4h guest/provider host/l4h-vmmgr/src kernel/configs tests/guest/abitest tests/guest/kvmtest.c tests/guest/init-kvmtest tests/run-kvmtest.sh >/dev/null
  git -C "$tmp/l4h" checkout -q "$pin"
  src=$tmp/l4h
fi
python3 "$(dirname "$0")/test-l4h-foreign-domain-probe.py" "$src"
python3 "$(dirname "$0")/test-l4h-kvm-inside-guest-poc.py" "$src"
python3 "$(dirname "$0")/test-l4h-production-primitives.py" "$src"

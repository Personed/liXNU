#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

TEST_DIR=$(cd "$(dirname "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes -pedantic \
  "$TEST_DIR/test-l4h-timer-mux.c" -o "$TMP/test-l4h-timer-mux"
"$TMP/test-l4h-timer-mux"

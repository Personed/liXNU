#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

REPO=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=$(mktemp -d)
trap 'rm -rf "$BUILD"' EXIT

${CC:-cc} -std=c11 -Wall -Wextra -Werror \
  "$REPO/tests/x86_64/fileset_member_audit_test.c" \
  "$REPO/xnu-ko/macho_parse_x86_64.c" \
  -o "$BUILD/fileset-member-audit-test"
"$BUILD/fileset-member-audit-test" "$BUILD/valid.kc"
${CC:-cc} -std=c11 -Wall -Wextra -Werror \
  "$REPO/tools/dev/x86_64/xnu-fileset-metadata.c" \
  "$REPO/xnu-ko/macho_parse_x86_64.c" \
  -o "$BUILD/xnu-fileset-metadata"
"$BUILD/xnu-fileset-metadata" --audit-fileset-members "$BUILD/valid.kc" |
  python3 -c 'import json,sys; report=json.load(sys.stdin); audit=report["member_backing_audit"]; assert audit["status"] == "accepted" and audit["fileset_entry_count"] == 2 and audit["audited_member_count"] == 2 and audit["backed_member_count"] == 2; print("fileset member backing JSON fixture passed")'

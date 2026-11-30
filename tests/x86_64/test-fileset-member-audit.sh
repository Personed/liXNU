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
"$BUILD/fileset-member-audit-test" "$BUILD/valid.kc" "$BUILD/rejected.kc" "$BUILD/rejected-symbols.kc"
${CC:-cc} -std=c11 -Wall -Wextra -Werror \
  "$REPO/tools/dev/x86_64/xnu-fileset-metadata.c" \
  "$REPO/xnu-ko/macho_parse_x86_64.c" \
  -o "$BUILD/xnu-fileset-metadata"
"$BUILD/xnu-fileset-metadata" --audit-fileset-members "$BUILD/valid.kc" |
  python3 -c 'import json,sys; report=json.load(sys.stdin); audit=report["member_backing_audit"]; assert audit["status"] == "accepted" and audit["fileset_entry_count"] == 2 and audit["audited_member_count"] == 2 and audit["backed_member_count"] == 2 and audit["member_with_symtab_count"] == 2 and audit["member_with_linkedit_count"] == 2 and audit["member_with_nonempty_nlist_count"] == 2 and audit["nlist_span_count"] == "2" and audit["nlist_entry_count"] == "4" and audit["nlist_byte_count"] == "64" and audit["nlist_span_overlap_pair_count"] == "0" and audit["nlist_span_overlap_analysis_complete"] is True and audit["failure_stage"] == "none" and audit["failed_member_ordinal"] == 0; print("fileset member symbol backing JSON fixture passed")'
"$BUILD/xnu-fileset-metadata" --audit-fileset-members "$BUILD/rejected.kc" |
  python3 -c 'import json,sys; report=json.load(sys.stdin); audit=report["member_backing_audit"]; assert audit["status"] == "rejected" and audit["failure_stage"] == "member_backing" and audit["failure_result"] == -8 and audit["failed_member_ordinal"] == 2 and audit["failed_member_location_valid"] is True and audit["failed_member_fileoff"] == "0x0000000000002000" and audit["failed_member_vmaddr"] == "0x0000000000102001"; print("fileset member backing failure JSON fixture passed")'
"$BUILD/xnu-fileset-metadata" --audit-fileset-members "$BUILD/rejected-symbols.kc" |
  python3 -c 'import json,sys; report=json.load(sys.stdin); audit=report["member_backing_audit"]; assert audit["status"] == "rejected" and audit["failure_stage"] == "member_symbols" and audit["failure_result"] == -8 and audit["failed_member_ordinal"] == 2 and audit["failed_member_location_valid"] is True and audit["failed_member_fileoff"] == "0x0000000000002000" and audit["failed_member_vmaddr"] == "0x0000000000102000" and audit["nlist_span_count"] == "1" and audit["nlist_entry_count"] == "2" and audit["nlist_byte_count"] == "32"; print("fileset nlist failure JSON fixture passed")'

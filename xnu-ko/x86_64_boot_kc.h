/* SPDX-License-Identifier: APSL-2.0 */
#pragma once

#include "macho_parse_x86_64.h"
#include "x86_64_boot_layout.h"
#include "x86_64_page_table_audit.h"

/*
 * Check the initial high aliases needed by the pinned XNU's primary
 * fileset handoff. The caller supplies metadata inspected from the same
 * collection, including the unslid VM address of its outer __TEXT
 * containing the header. This profile accepts KC_hdrs_vaddr as a low
 * physical address and outer-only chained-fixup metadata.
 *
 * The outer and kernel headers must be supervisor-writable and the fixup
 * blob supervisor-readable in the supplied snapshot. This checks their
 * placement only. The caller must establish matching snapshot bytes, full
 * page-table ownership, segment/kext staging and fixup state separately.
 */
int xnu_x86_boot_kc_validate(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr);

/*
 * Prepare a separate revision-1 candidate from revision-0 core fields and
 * validate the header/fixup mappings above. Caller must supply distinct,
 * input/output objects that are disjoint from each other and all other input
 * objects; revision-1-only input fields must be
 * zero. On a validation failure after copying,
 * the candidate is zeroed; argument failures before copying leave it untouched.
 * A successful candidate is still not bootable without the remaining checks.
 */
int xnu_x86_boot_kc_prepare(
	struct xnu_x86_boot_args *out,
	const struct xnu_x86_boot_args *base,
	xnu_boot_u64 header_pa, xnu_boot_u64 slide,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr);

/*
 * Validate the outer LC_UNIXTHREAD entry against all outer segment records
 * and the supplied page-table snapshot. The caller must provide the complete
 * outer segment list, bind it and fileset metadata to the same immutable
 * collection, and establish that
 * the staged bytes match it. The entry's first byte must lie in one executable
 * file-backed segment and map through a supervisor-executable alias.
 * Further instruction bytes and all other entry requirements need their own
 * validation before a transition.
 */
#define XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS 1024U
int xnu_x86_boot_kc_validate_entry(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr,
	const struct xnu_macho_x86_64_segment *outer_segments,
	unsigned int outer_segment_count,
	xnu_boot_u64 collection_bytes);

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

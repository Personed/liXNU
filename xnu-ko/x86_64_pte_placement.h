/* SPDX-License-Identifier: APSL-2.0 */
#pragma once

/*
 * Pure synthetic x86_64 page-table placement validation.
 *
 * This helper validates a final physical placement plan only. It never writes
 * table bytes, never installs a translation root, and knows nothing about
 * leases, FKI, CR3, XNU execution, or production boot memory ownership.
 */

#ifndef __KERNEL__
#include <stddef.h>
#endif

#include "x86_64_boot_args.h"

#define XNU_X86_PTE_PAGE_BYTES 4096ULL

struct xnu_x86_pte_span {
	xnu_boot_u64 pa;
	xnu_boot_u64 size;
};

enum xnu_x86_pte_object_kind {
	XNU_X86_PTE_OBJECT_BOOTKC_IMAGE = 0,
	XNU_X86_PTE_OBJECT_BOOT_ARGS,
	XNU_X86_PTE_OBJECT_MEMORY_MAP,
	XNU_X86_PTE_OBJECT_DEVICE_TREE,
	XNU_X86_PTE_OBJECT_ENTRY_CODE,
	XNU_X86_PTE_OBJECT_ENTRY_STACK,
	XNU_X86_PTE_OBJECT_HANDOFF,
	XNU_X86_PTE_OBJECT_COPY,
	XNU_X86_PTE_OBJECT_ZERO_FILL,
	XNU_X86_PTE_OBJECT_BOOTSTRAP_ALLOC,
	XNU_X86_PTE_OBJECT_KIND_COUNT
};

struct xnu_x86_pte_object_span {
	struct xnu_x86_pte_span span;
	unsigned int kind;
};

struct xnu_x86_pte_placement_input {
	struct xnu_x86_pte_span owned;
	struct xnu_x86_pte_span early_table_region;
	struct xnu_x86_pte_span table_image;
	xnu_boot_u64 root_pa;
	const struct xnu_x86_pte_object_span *objects;
	size_t object_count;
	/* Exact post-image pinned-table span represented by table_image; zero size means none.
	 * When nonzero it must exactly equal table_image and be positioned after
	 * the modeled BootKC image span.
	 */
	struct xnu_x86_pte_span identity;
	/* Optional diagnostic output; set to the conflicting object index when available. */
	unsigned int *conflict_index;
};

/*
 * Returns zero for a valid final placement plan.
 *
 * Error classification:
 *   -EINVAL for malformed input, zero-sized spans, invalid alignment, invalid
 *           object kinds, or arithmetic overflow;
 *   -ERANGE when containment fails inside owned or early-table regions, or a
 *           modeled object is outside the owned extent;
 *   -EADDRINUSE when the early-table region or table image overlaps a modeled
 *           object. The exact object is reported through conflict_index when
 *           supplied. An overlap is accepted only when the object, identity,
 *           and table image are the exact same nonzero span.
 */
int xnu_x86_pte_validate_table_placement(
	const struct xnu_x86_pte_placement_input *input);

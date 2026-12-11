/* SPDX-License-Identifier: APSL-2.0 */
#pragma once

#include "x86_64_boot_args.h"

#ifndef __KERNEL__
#include <stddef.h>
#endif

struct xnu_x86_page_table_snapshot {
	const xnu_boot_u64 *entries;
	size_t size;
	xnu_boot_u64 pa;
	xnu_boot_u64 root_pa;
	unsigned int physical_bits;
};

/*
 * Check a private, stable snapshot of four-level x86_64 page tables.
 * Every reachable table must fit in the buffer and every present 4 KiB
 * or 2 MiB leaf must fit in the caller's owned physical region. The
 * snapshot itself must be sourced wholly from that region. The selected
 * profile uses plain physical addresses, NX, and zero absent entries.
 * The walk returns -E2BIG after 8192 table visits. Each path to a shared
 * page counts as a visit, including the low and high bootstrap aliases.
 * Reusing a table page already present on the same top-down path is a
 * structural cycle and returns -ELOOP; sharing a table across independent
 * paths remains valid. Partial overlap between physical leaf extents returns
 * -EADDRINUSE. Repeating the exact same leaf address and size is accepted as
 * a structural alias only; expected-mapping checks must validate each alias.
 * Malformed or nonzero-absent entries return -ENOEXEC, addresses outside the
 * configured physical width return -EOVERFLOW, unaligned large leaves return
 * -EINVAL, and tables or leaves outside the snapshot/owned extent return
 * -ERANGE. Unsupported leaf levels return -EOPNOTSUPP. The full audit may
 * allocate temporary leaf-overlap tracking memory proportional to the
 * snapshot entry count and returns -ENOMEM if allocation fails; kernel
 * callers must therefore use a sleepable context.
 *
 * This checks physical coverage. The caller still owns pinning, mapping
 * permissions and virtual layout, and must keep the verified tables stable
 * until entry. This function neither reads CR3 nor installs any mapping.
 */
int xnu_x86_page_table_audit(const struct xnu_x86_page_table_snapshot *snapshot,
			     xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes);

#define XNU_X86_PAGE_WRITE (1U << 0)
#define XNU_X86_PAGE_EXEC (1U << 1)
#define XNU_X86_PAGE_USER (1U << 2)

struct xnu_x86_page_table_range {
	xnu_boot_u64 va;
	xnu_boot_u64 pa;
	xnu_boot_u64 size;
	xnu_boot_u64 leaf_size;
	unsigned int permissions;
};

/*
 * Check the same snapshot format against the complete expected virtual layout.
 * Ranges must be sorted by unsigned canonical VA, disjoint in VA, and aligned
 * (VA, PA and size) to their specified 4 KiB or 2 MiB leaf size. Each leaf must
 * match the declared PA, size, and effective WRITE/EXEC/USER permissions, and
 * every range must be mapped in full. Physical aliases, including different
 * leaf sizes backing the same bytes, require a declaration for each VA.
 *
 * Use this when the intended layout is known independently of the snapshot,
 * for example for the hosted XNU idle kernel alias, physmap and __HIB aliases.
 * The walk checks containment and structure with the same table visit bound.
 * It returns -EINVAL for an invalid range list, -ENOENT for a missing leaf,
 * -ENOEXEC for an unexpected leaf or leaf size, -ERANGE for a mismatched PA,
 * and -EPERM for a permission mismatch. No leaf tracking allocation is needed.
 */
int xnu_x86_page_table_audit_ranges(
	const struct xnu_x86_page_table_snapshot *snapshot,
	xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes,
	const struct xnu_x86_page_table_range *ranges, size_t range_count);

/*
 * Audit the complete expected layout, then require W^X across physical
 * mappings represented by this root. Return -EPERM if any physical byte
 * has both effective rights, even through distinct VAs or leaf sizes.
 * Uses temporary memory proportional to range_count and must be called
 * from a sleepable context in Linux. The caller must check additional roots,
 * Linux aliases, and CPU permission controls separately.
 */
int xnu_x86_page_table_audit_ranges_no_wx(
	const struct xnu_x86_page_table_snapshot *snapshot,
	xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes,
	const struct xnu_x86_page_table_range *ranges, size_t range_count);

struct xnu_x86_expected_mapping {
	xnu_boot_u64 va;
	xnu_boot_u64 pa;
	xnu_boot_u64 size;
	unsigned int permissions;
	unsigned int permission_mask;
};

/*
 * Check that a short handoff object, such as the entry code, stack, or
 * boot arguments, maps to the intended contiguous physical bytes. Readability
 * follows from presence in this profile. Flag bits in permission_mask must
 * equal the combined page table permission bits in permissions. The
 * caller must establish CR0.WP, EFER.NXE and its CPU protection policy.
 * Each lookup uses the same 8192-visit budget across the entire range.
 * Use the full audit to check the other branches of the root as well.
 */
int xnu_x86_page_table_check_mapping(
	const struct xnu_x86_page_table_snapshot *snapshot,
	xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes,
	const struct xnu_x86_expected_mapping *expected);

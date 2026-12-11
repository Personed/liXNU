// SPDX-License-Identifier: APSL-2.0
#include "x86_64_page_table_audit.h"
#include "x86_64_boot_ptd.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define PAGE_BYTES 4096ULL
#define LARGE_BYTES (1ULL << 21)
#define BASE 0x200000ULL
#define OWNED_BYTES (2 * LARGE_BYTES)
#define ENTRIES 512U
#define PRESENT_RW 3ULL
#define LARGE (1ULL << 7)
#define LARGE_PAT (1ULL << 12)
#define NX (1ULL << 63)
#define HIGH_ALIAS 0xffffff8000000000ULL

static xnu_boot_u64 pages[4 * ENTRIES];
#define ENTRY(page, slot) pages[(page) * ENTRIES + (slot)]
static const struct xnu_x86_page_table_snapshot snapshot = {
	.entries = pages,
	.size = sizeof(pages),
	.pa = BASE,
	.root_pa = BASE,
	.physical_bits = 46,
};

static void make_tables(void)
{
	memset(pages, 0, sizeof(pages));
	ENTRY(0, 0) = (BASE + PAGE_BYTES) | PRESENT_RW;
	ENTRY(0, 511) = ENTRY(0, 0); /* The high alias shares the low walk. */
	ENTRY(1, 0) = (BASE + 2 * PAGE_BYTES) | PRESENT_RW;
	ENTRY(2, 1) = (BASE + 3 * PAGE_BYTES) | PRESENT_RW;
	ENTRY(2, 2) = (BASE + LARGE_BYTES) | PRESENT_RW | LARGE | LARGE_PAT | NX;
	ENTRY(3, 0) = BASE | PRESENT_RW;
	ENTRY(3, 1) = (BASE + LARGE_BYTES - PAGE_BYTES) | PRESENT_RW | NX;
}

static void test_owned_leaves(void)
{
	make_tables();
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == 0);
	ENTRY(3, 1) = (BASE + OWNED_BYTES) | PRESENT_RW | NX;
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -ERANGE);
	make_tables();
	ENTRY(2, 2) += LARGE_BYTES;
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -ERANGE);
	make_tables();
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES - PAGE_BYTES) == -ERANGE);
}

static void test_bad_entries_and_snapshot(void)
{
	struct xnu_x86_page_table_snapshot changed = snapshot;

	make_tables();
	changed.root_pa += sizeof(pages);
	assert(xnu_x86_page_table_audit(&changed, BASE, OWNED_BYTES) == -ERANGE);
	changed = snapshot;
	changed.size -= PAGE_BYTES;
	assert(xnu_x86_page_table_audit(&changed, BASE, OWNED_BYTES) == -ERANGE);
	ENTRY(2, 2) |= 1ULL << 14;
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -EINVAL);
	ENTRY(2, 2) |= 1ULL << 52;
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -ENOEXEC);
	make_tables();
	ENTRY(1, 0) = PRESENT_RW | LARGE;
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -EOPNOTSUPP);
	make_tables();
	ENTRY(3, 0) |= 1ULL << 46;
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -EOVERFLOW);
	make_tables();
	ENTRY(3, 2) = 2; /* Absent but contains flags. */
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -ENOEXEC);
	memset(pages, 0, sizeof(pages));
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -ENOEXEC);
}


static void test_cycles_and_leaf_overlap(void)
{
	struct xnu_x86_expected_mapping alias = {
		.va = LARGE_BYTES + 2 * PAGE_BYTES,
		.pa = BASE + LARGE_BYTES - PAGE_BYTES,
		.size = 16,
		.permissions = XNU_X86_PAGE_WRITE,
		.permission_mask = XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER,
	};

	make_tables();
	ENTRY(1, 0) = (BASE + PAGE_BYTES) | PRESENT_RW;
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -ELOOP);

	make_tables();
	ENTRY(3, 1) = (BASE + LARGE_BYTES + PAGE_BYTES) | PRESENT_RW | NX;
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -EADDRINUSE);

	/* Repeating the exact same small leaf is a structural alias, not overlap. */
	make_tables();
	ENTRY(3, 2) = ENTRY(3, 1);
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == 0);
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES, &alias) == 0);
}

static void test_declared_ranges(void)
{
	const xnu_boot_u64 aliased_pa = BASE + LARGE_BYTES;
	const struct xnu_x86_page_table_range ranges[] = {
		{ HIGH_ALIAS + LARGE_BYTES, aliased_pa, 2 * PAGE_BYTES, PAGE_BYTES,
		  XNU_X86_PAGE_WRITE | XNU_X86_PAGE_EXEC },
		{ HIGH_ALIAS + 2 * LARGE_BYTES, aliased_pa, LARGE_BYTES, LARGE_BYTES,
		  XNU_X86_PAGE_WRITE },
	};
	const struct xnu_x86_page_table_range low_high_ranges[] = {
		{ LARGE_BYTES, aliased_pa, 2 * PAGE_BYTES, PAGE_BYTES, XNU_X86_PAGE_WRITE },
		{ 2 * LARGE_BYTES, aliased_pa, LARGE_BYTES, LARGE_BYTES, XNU_X86_PAGE_WRITE },
		ranges[0], ranges[1],
	};
	struct xnu_x86_page_table_range invalid[2];
	const size_t count = sizeof(ranges) / sizeof(ranges[0]);

	make_tables();
	ENTRY(0, 0) = 0;
	ENTRY(3, 0) = aliased_pa | PRESENT_RW;
	ENTRY(3, 1) = (aliased_pa + PAGE_BYTES) | PRESENT_RW;
	/* The two executable pages are also visible through an NX large page. */
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -EADDRINUSE);
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == 0);
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, 1) == -ENOEXEC);

	/* Check unsigned VA order and independent permissions through shared tables. */
	ENTRY(0, 0) = ENTRY(0, 511) | NX;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, low_high_ranges,
					      sizeof(low_high_ranges) / sizeof(low_high_ranges[0])) == 0);
	/* Without a declaration, the extra exact alias is unexpected. */
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == -ENOEXEC);
	ENTRY(0, 0) = 0;
	ENTRY(3, 1) = 0;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == -ENOENT);
	ENTRY(3, 1) = (aliased_pa + 2 * PAGE_BYTES) | PRESENT_RW;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == -ERANGE);
	ENTRY(3, 1) = (aliased_pa + PAGE_BYTES) | PRESENT_RW;
	ENTRY(0, 511) |= NX;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == -EPERM);
	ENTRY(0, 511) &= ~NX;
	ENTRY(2, 2) = 0;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == -ENOENT);
	ENTRY(2, 1) = aliased_pa | PRESENT_RW | LARGE;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == -ENOEXEC);
	ENTRY(2, 1) = (BASE + 3 * PAGE_BYTES) | PRESENT_RW;
	ENTRY(2, 2) = (BASE + OWNED_BYTES) | PRESENT_RW | LARGE;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == -ERANGE);
	ENTRY(1, 0) = (BASE + PAGE_BYTES) | PRESENT_RW;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == -ELOOP);

	invalid[0] = ranges[1];
	invalid[1] = ranges[0];
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, invalid, count) == -EINVAL);
	invalid[0] = ranges[0];
	invalid[0].size = LARGE_BYTES + PAGE_BYTES;
	invalid[1] = ranges[1];
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, 3 * LARGE_BYTES, invalid, count) == -EINVAL);
	invalid[0] = ranges[0];
	invalid[0].va = (1ULL << 47) - PAGE_BYTES;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, invalid, count) == -EINVAL);
	invalid[0] = ranges[0];
	invalid[0].leaf_size = 1ULL << 30;
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, invalid, count) == -EINVAL);
}

static void test_work_limit(void)
{
	unsigned int i;

	make_tables();
	for (i = 0; i < ENTRIES; i++) {
		ENTRY(0, i) = ENTRY(0, 0);
		ENTRY(1, i) = ENTRY(1, 0);
	}
	assert(xnu_x86_page_table_audit(&snapshot, BASE, OWNED_BYTES) == -E2BIG);
}

static void test_bootstrap_tree(void)
{
	static xnu_boot_u64 boot_pages[6 * ENTRIES];
	const xnu_boot_u64 base = 511 * LARGE_BYTES;
	struct xnu_x86_page_table_snapshot boot = {
		.entries = boot_pages,
		.size = sizeof(boot_pages),
		.pa = base,
		.root_pa = base,
		.physical_bits = 46,
	};
	xnu_boot_u64 *directory = boot_pages + 2 * ENTRIES;
	unsigned int i;

	/* Compare the ready-to-install tree after the top-level rebases. */
	boot_pages[0] = (base + PAGE_BYTES) | PRESENT_RW;
	boot_pages[511] = boot_pages[0];
	for (i = 0; i < 4; i++)
		boot_pages[ENTRIES + i] = (base + (2 + i) * PAGE_BYTES) | PRESENT_RW;
	assert(xnu_x86_boot_ptd_build(directory, XNU_X86_BOOT_PTD_ENTRIES,
				       base, OWNED_BYTES) == 0);
	assert(xnu_x86_page_table_audit(&boot, base, OWNED_BYTES) == 0);
	directory[0] = PRESENT_RW | LARGE;
	assert(xnu_x86_page_table_audit(&boot, base, OWNED_BYTES) == -ERANGE);

	/* Remove the low path so only the high alias sees this leaf. */
	boot_pages[0] = 0;
	assert(xnu_x86_page_table_audit(&boot, base, OWNED_BYTES) == -ERANGE);
	directory[0] = 0;
	assert(xnu_x86_page_table_audit(&boot, base, OWNED_BYTES) == 0);
}

static void test_expected_physical_mapping(void)
{
	struct xnu_x86_expected_mapping expected = {
		.va = LARGE_BYTES + PAGE_BYTES - 16,
		.pa = BASE + PAGE_BYTES - 16,
		.size = 32,
		.permissions = XNU_X86_PAGE_WRITE,
		.permission_mask = XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER,
	};

	make_tables();
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == -ERANGE);
	ENTRY(3, 1) = (BASE + PAGE_BYTES) | PRESENT_RW;
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == 0);
	ENTRY(3, 1) = 0;
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == -ENOENT);
}

static void test_effective_permissions(void)
{
	const unsigned int all = XNU_X86_PAGE_WRITE | XNU_X86_PAGE_EXEC |
				 XNU_X86_PAGE_USER;
	struct xnu_x86_expected_mapping expected = {
		.va = 0xffffff8000400020ULL,
		.pa = BASE + LARGE_BYTES + 32,
		.size = 16,
		.permissions = XNU_X86_PAGE_WRITE,
		.permission_mask = all,
	};

	make_tables();
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == 0);
	/* The leaf supports user writes and execution in isolation. Ancestors
	 * remove user access and set NX for the high alias.
	 */
	ENTRY(2, 2) |= 1ULL << 2;
	ENTRY(2, 2) &= ~NX;
	ENTRY(0, 511) |= NX;
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == 0);
	expected.permissions |= XNU_X86_PAGE_EXEC;
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == -EPERM);
	expected.va = 2 * LARGE_BYTES + 32; /* The low alias remains executable. */
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == 0);
	ENTRY(1, 0) &= ~(1ULL << 1);
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == -EPERM);
}

static void test_write_execute_aliases(void)
{
	const xnu_boot_u64 alias_pa = BASE + LARGE_BYTES;
	struct xnu_x86_page_table_range ranges[] = {
		{ HIGH_ALIAS + LARGE_BYTES, alias_pa + PAGE_BYTES, 2 * PAGE_BYTES,
		  PAGE_BYTES, XNU_X86_PAGE_EXEC },
		{ HIGH_ALIAS + 2 * LARGE_BYTES, alias_pa, LARGE_BYTES, LARGE_BYTES,
		  XNU_X86_PAGE_WRITE },
	};
	const size_t count = sizeof(ranges) / sizeof(ranges[0]);

	make_tables();
	ENTRY(0, 0) = 0;
	ENTRY(3, 0) = ranges[0].pa | 1;
	ENTRY(3, 1) = (ranges[0].pa + PAGE_BYTES) | 1;
	/* Different VAs and leaf sizes still overlap in physical memory. */
	assert(xnu_x86_page_table_audit_ranges(&snapshot, BASE, OWNED_BYTES, ranges, count) == 0);
	assert(xnu_x86_page_table_audit_ranges_no_wx(&snapshot, BASE, OWNED_BYTES, ranges, count)
	       == -EPERM);

	/* An overlapping read-only, non-executable alias does not add write access. */
	ranges[1].permissions = 0;
	ENTRY(2, 2) &= ~2ULL;
	assert(xnu_x86_page_table_audit_ranges_no_wx(&snapshot, BASE, OWNED_BYTES, ranges, count)
	       == 0);
	ranges[1].permissions = XNU_X86_PAGE_WRITE;
	ENTRY(2, 2) |= PRESENT_RW;

	/* Adjacent physical ranges do not overlap. */
	ranges[0].pa = alias_pa - 2 * PAGE_BYTES;
	ENTRY(3, 0) = ranges[0].pa | 1;
	ENTRY(3, 1) = (ranges[0].pa + PAGE_BYTES) | 1;
	assert(xnu_x86_page_table_audit_ranges_no_wx(&snapshot, BASE, OWNED_BYTES, ranges, count)
	       == 0);

	/* A single writable and executable mapping also fails. */
	ranges[0].permissions |= XNU_X86_PAGE_WRITE;
	ENTRY(3, 0) |= PRESENT_RW;
	ENTRY(3, 1) |= PRESENT_RW;
	assert(xnu_x86_page_table_audit_ranges_no_wx(&snapshot, BASE, OWNED_BYTES, ranges, count)
	       == -EPERM);
}

static void test_invalid_virtual_ranges(void)
{
	struct xnu_x86_expected_mapping expected = {
		.va = (1ULL << 47) - 16,
		.pa = BASE,
		.size = 32,
	};

	make_tables();
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == -EINVAL);
	expected.va = UINT64_MAX - 15;
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == -EINVAL);
	expected.va = LARGE_BYTES;
	expected.permissions = XNU_X86_PAGE_WRITE;
	assert(xnu_x86_page_table_check_mapping(&snapshot, BASE, OWNED_BYTES,
						 &expected) == -EINVAL);
}

int main(void)
{
	test_owned_leaves();
	test_bad_entries_and_snapshot();
	test_cycles_and_leaf_overlap();
	test_declared_ranges();
	test_write_execute_aliases();
	test_work_limit();
	test_bootstrap_tree();
	test_expected_physical_mapping();
	test_effective_permissions();
	test_invalid_virtual_ranges();
	puts("xnu x86 page table ownership fixtures passed");
	return 0;
}

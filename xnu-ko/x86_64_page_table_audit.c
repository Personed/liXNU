// SPDX-License-Identifier: APSL-2.0
#include "x86_64_page_table_audit.h"

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/sort.h>
#else
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#endif

#define PT_BYTES (1ULL << 12)
#define PT_PAGE_MASK (PT_BYTES - 1)
#define PT_ENTRIES 512U
/* Count visits, including repeated aliases of the same table page. */
#define PT_MAX_VISITS 8192U
#define PT_LARGE_BYTES (1ULL << 21)
#define PTE_PRESENT 1ULL
#define PTE_WRITE (1ULL << 1)
#define PTE_USER (1ULL << 2)
#define PTE_LARGE (1ULL << 7)
#define PTE_LARGE_PAT (1ULL << 12)
#define PTE_NX (1ULL << 63)
#define ALL_PERMISSIONS (XNU_X86_PAGE_WRITE | XNU_X86_PAGE_EXEC | XNU_X86_PAGE_USER)

struct leaf_span {
	xnu_boot_u64 pa;
	xnu_boot_u64 size;
};

struct range_walk {
	const struct xnu_x86_page_table_range *ranges;
	size_t count;
	size_t index;
	xnu_boot_u64 offset;
};

struct audit {
	const struct xnu_x86_page_table_snapshot *snapshot;
	xnu_boot_u64 owned_pa;
	xnu_boot_u64 owned_bytes;
	xnu_boot_u64 address_mask;
	unsigned int visits;
	bool mapped;
	struct leaf_span *leaves;
	size_t leaf_count;
	size_t leaf_capacity;
	struct range_walk *layout;
};

static void *audit_calloc(size_t count, size_t size)
{
#ifdef __KERNEL__
	return kvcalloc(count, size, GFP_KERNEL);
#else
	return calloc(count, size);
#endif
}

static void audit_free(void *memory)
{
#ifdef __KERNEL__
	kvfree(memory);
#else
	free(memory);
#endif
}

static bool span_contains(xnu_boot_u64 base, xnu_boot_u64 bytes,
			  xnu_boot_u64 pa, xnu_boot_u64 size)
{
	return pa >= base && size <= bytes && pa - base <= bytes - size;
}

static int record_leaf(struct audit *audit, xnu_boot_u64 pa, xnu_boot_u64 size)
{
	size_t i;

	if (!audit->leaves)
		return 0;
	for (i = 0; i < audit->leaf_count; i++) {
		const struct leaf_span *leaf = &audit->leaves[i];

		if (leaf->pa == pa && leaf->size == size)
			return 0;
		if (pa < leaf->pa + leaf->size && leaf->pa < pa + size)
			return -EADDRINUSE;
	}
	if (audit->leaf_count >= audit->leaf_capacity)
		return -E2BIG;
	audit->leaves[audit->leaf_count].pa = pa;
	audit->leaves[audit->leaf_count].size = size;
	audit->leaf_count++;
	return 0;
}

static int match_leaf(struct range_walk *layout, xnu_boot_u64 va,
		      xnu_boot_u64 pa, xnu_boot_u64 size, unsigned int permissions)
{
	const struct xnu_x86_page_table_range *range;
	xnu_boot_u64 expected_va;

	if (layout->index == layout->count)
		return -ENOEXEC;
	range = &layout->ranges[layout->index];
	expected_va = range->va + layout->offset;
	if (va > expected_va)
		return -ENOENT;
	if (va < expected_va || size != range->leaf_size)
		return -ENOEXEC;
	if (pa != range->pa + layout->offset)
		return -ERANGE;
	if (permissions != range->permissions)
		return -EPERM;

	layout->offset += size;
	if (layout->offset == range->size) {
		layout->index++;
		layout->offset = 0;
	}
	return 0;
}

static int read_table(struct audit *audit, xnu_boot_u64 table_pa,
		      const xnu_boot_u64 **table)
{
	const struct xnu_x86_page_table_snapshot *snapshot = audit->snapshot;

	if (++audit->visits > PT_MAX_VISITS)
		return -E2BIG;
	if (!span_contains(snapshot->pa, snapshot->size, table_pa, PT_BYTES))
		return -ERANGE;
	*table = snapshot->entries + (size_t)(table_pa - snapshot->pa) /
		 sizeof(**table);
	return 0;
}

static int decode_entry(const struct audit *audit, xnu_boot_u64 entry,
			unsigned int level, xnu_boot_u64 *pa,
			xnu_boot_u64 *leaf_size)
{
	if (!(entry & PTE_PRESENT))
		return -ENOEXEC;
	if (entry & ~(audit->address_mask | PT_PAGE_MASK | PTE_NX)) {
		const xnu_boot_u64 physical_field = entry &
			(((1ULL << 52) - 1) & ~(xnu_boot_u64)PT_PAGE_MASK);

		if (physical_field & ~audit->address_mask)
			return -EOVERFLOW;
		return -ENOEXEC;
	}
	*pa = entry & audit->address_mask;
	if (level == 1) {
		*leaf_size = PT_BYTES;
	} else if (entry & PTE_LARGE) {
		if (level != 2)
			return -EOPNOTSUPP;
		*leaf_size = PT_LARGE_BYTES;
		*pa &= ~PTE_LARGE_PAT;
		if (*pa & (PT_LARGE_BYTES - 1))
			return -EINVAL;
	} else {
		*leaf_size = 0;
		return 0;
	}
	if (!span_contains(audit->owned_pa, audit->owned_bytes, *pa, *leaf_size))
		return -ERANGE;
	return 0;
}

static unsigned int restrict_permissions(unsigned int permissions, xnu_boot_u64 entry)
{
	if (!(entry & PTE_WRITE))
		permissions &= ~XNU_X86_PAGE_WRITE;
	if (entry & PTE_NX)
		permissions &= ~XNU_X86_PAGE_EXEC;
	if (!(entry & PTE_USER))
		permissions &= ~XNU_X86_PAGE_USER;
	return permissions;
}

static int walk(struct audit *audit, xnu_boot_u64 table_pa, xnu_boot_u64 *path,
		unsigned int depth, xnu_boot_u64 table_va, unsigned int permissions)
{
	const xnu_boot_u64 *table;
	const unsigned int level = 4 - depth;
	const unsigned int shift = 12 + 9 * (level - 1);
	unsigned int i;
	int err;

	for (i = 0; i < depth; i++) {
		if (path[i] == table_pa)
			return -ELOOP;
	}
	path[depth] = table_pa;
	err = read_table(audit, table_pa, &table);
	if (err)
		return err;

	for (i = 0; i < PT_ENTRIES; i++) {
		xnu_boot_u64 entry = table[i];
		xnu_boot_u64 va, pa, size;
		unsigned int effective;

		if (!entry)
			continue;
		err = decode_entry(audit, entry, level, &pa, &size);
		if (err)
			return err;
		va = table_va | ((xnu_boot_u64)i << shift);
		/* Sign extend bit 47 at the top level, before descending. */
		if (!depth && i >= PT_ENTRIES / 2)
			va |= 0xffffULL << 48;
		effective = restrict_permissions(permissions, entry);
		if (!size) {
			err = walk(audit, pa, path, depth + 1, va, effective);
			if (err)
				return err;
		} else {
			if (audit->layout)
				err = match_leaf(audit->layout, va, pa, size, effective);
			else
				err = record_leaf(audit, pa, size);
			if (err)
				return err;
			audit->mapped = true;
		}
	}
	return 0;
}

static int init_audit(struct audit *audit,
		      const struct xnu_x86_page_table_snapshot *snapshot,
		      xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes,
		      int track_leaves)
{
	xnu_boot_u64 physical_limit;
	size_t entry_count;

	if (!snapshot || !snapshot->entries || !snapshot->size || !owned_bytes ||
	    snapshot->physical_bits < 32 || snapshot->physical_bits > 52 ||
	    ((snapshot->pa | snapshot->root_pa | snapshot->size |
	      owned_pa | owned_bytes) & PT_PAGE_MASK))
		return -EINVAL;
	physical_limit = 1ULL << snapshot->physical_bits;
	if (owned_pa >= physical_limit || owned_bytes > physical_limit - owned_pa ||
	    !span_contains(owned_pa, owned_bytes, snapshot->pa, snapshot->size))
		return -ERANGE;
	*audit = (struct audit) {
		.snapshot = snapshot,
		.owned_pa = owned_pa,
		.owned_bytes = owned_bytes,
		.address_mask = (physical_limit - 1) & ~PT_PAGE_MASK,
	};
	if (!track_leaves)
		return 0;

	entry_count = snapshot->size / sizeof(snapshot->entries[0]);
	if (entry_count > (size_t)~0ULL / sizeof(*audit->leaves))
		return -EINVAL;
	audit->leaves = audit_calloc(entry_count, sizeof(*audit->leaves));
	if (!audit->leaves)
		return -ENOMEM;
	audit->leaf_capacity = entry_count;
	return 0;
}

int xnu_x86_page_table_audit(const struct xnu_x86_page_table_snapshot *snapshot,
			     xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes)
{
	xnu_boot_u64 path[4];
	struct audit audit;
	int err;

	err = init_audit(&audit, snapshot, owned_pa, owned_bytes, 1);
	if (err)
		return err;
	err = walk(&audit, snapshot->root_pa, path, 0, 0, ALL_PERMISSIONS);
	if (!err)
		err = audit.mapped ? 0 : -ENOEXEC;
	audit_free(audit.leaves);
	return err;
}

static int lookup(struct audit *audit, xnu_boot_u64 va, xnu_boot_u64 *pa,
		  xnu_boot_u64 *available, unsigned int *permissions)
{
	xnu_boot_u64 table_pa = audit->snapshot->root_pa;
	unsigned int level;

	*permissions = ALL_PERMISSIONS;
	for (level = 4; level; level--) {
		const xnu_boot_u64 *table;
		xnu_boot_u64 entry, size;
		unsigned int shift = 12 + 9 * (level - 1);
		int err;

		err = read_table(audit, table_pa, &table);
		if (err)
			return err;
		entry = table[(va >> shift) & (PT_ENTRIES - 1)];
		if (!entry)
			return -ENOENT;
		err = decode_entry(audit, entry, level, &table_pa, &size);
		if (err)
			return err;
		*permissions = restrict_permissions(*permissions, entry);
		if (size) {
			xnu_boot_u64 offset = va & (size - 1);

			*pa = table_pa + offset;
			*available = size - offset;
			return 0;
		}
	}
	return -ENOEXEC;
}

static bool canonical_span(xnu_boot_u64 va, xnu_boot_u64 size)
{
	xnu_boot_u64 half = va >> 47;

	return size && size - 1 <= ~(xnu_boot_u64)0 - va &&
	       (half == 0 || half == 0x1ffff) &&
	       (va + (size - 1)) >> 47 == half;
}

int xnu_x86_page_table_audit_ranges(
	const struct xnu_x86_page_table_snapshot *snapshot,
	xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes,
	const struct xnu_x86_page_table_range *ranges, size_t range_count)
{
	struct range_walk layout = { .ranges = ranges, .count = range_count };
	xnu_boot_u64 path[4];
	struct audit audit;
	size_t i;
	int err;

	if (!ranges || !range_count)
		return -EINVAL;
	err = init_audit(&audit, snapshot, owned_pa, owned_bytes, 0);
	if (err)
		return err;
	for (i = 0; i < range_count; i++) {
		const struct xnu_x86_page_table_range *range = &ranges[i];

		if ((range->leaf_size != PT_BYTES && range->leaf_size != PT_LARGE_BYTES) ||
		    !canonical_span(range->va, range->size) ||
		    ((range->va | range->pa | range->size) & (range->leaf_size - 1)) ||
		    (range->permissions & ~ALL_PERMISSIONS))
			return -EINVAL;
		if (i && (range->va < ranges[i - 1].va ||
			  range->va - ranges[i - 1].va < ranges[i - 1].size))
			return -EINVAL;
		if (!span_contains(owned_pa, owned_bytes, range->pa, range->size))
			return -ERANGE;
	}

	audit.layout = &layout;
	err = walk(&audit, snapshot->root_pa, path, 0, 0, ALL_PERMISSIONS);
	if (err)
		return err;
	return layout.index == layout.count ? 0 : -ENOENT;
}

struct wx_span {
	xnu_boot_u64 start;
	xnu_boot_u64 end;
	unsigned int permissions;
};

static int compare_wx_spans(const void *left, const void *right)
{
	const struct wx_span *a = left, *b = right;

	return (a->start > b->start) - (a->start < b->start);
}

int xnu_x86_page_table_audit_ranges_no_wx(
	const struct xnu_x86_page_table_snapshot *snapshot,
	xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes,
	const struct xnu_x86_page_table_range *ranges, size_t range_count)
{
	const unsigned int wx = XNU_X86_PAGE_WRITE | XNU_X86_PAGE_EXEC;
	xnu_boot_u64 writable_end = 0, executable_end = 0;
	struct wx_span *spans;
	size_t i, count = 0;
	int err;

	err = xnu_x86_page_table_audit_ranges(snapshot, owned_pa, owned_bytes,
					     ranges, range_count);
	if (err)
		return err;
	spans = audit_calloc(range_count, sizeof(*spans));
	if (!spans)
		return -ENOMEM;
	for (i = 0; i < range_count; i++) {
		const struct xnu_x86_page_table_range *range = &ranges[i];
		unsigned int permissions = range->permissions & wx;

		if (permissions == wx) {
			err = -EPERM;
			goto out;
		}
		if (permissions)
			spans[count++] = (struct wx_span) {
				.start = range->pa,
				.end = range->pa + range->size,
				.permissions = permissions,
			};
	}
#ifdef __KERNEL__
	sort(spans, count, sizeof(*spans), compare_wx_spans, NULL);
#else
	qsort(spans, count, sizeof(*spans), compare_wx_spans);
#endif
	/* Earlier starts can overlap only if their furthest end exceeds this start. */
	for (i = 0; i < count; i++) {
		const struct wx_span *span = &spans[i];

		if (span->permissions == XNU_X86_PAGE_WRITE) {
			if (span->start < executable_end) {
				err = -EPERM;
				break;
			}
			if (span->end > writable_end)
				writable_end = span->end;
		} else {
			if (span->start < writable_end) {
				err = -EPERM;
				break;
			}
			if (span->end > executable_end)
				executable_end = span->end;
		}
	}
out:
	audit_free(spans);
	return err;
}

int xnu_x86_page_table_check_mapping(
	const struct xnu_x86_page_table_snapshot *snapshot,
	xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes,
	const struct xnu_x86_expected_mapping *expected)
{
	xnu_boot_u64 offset = 0;
	struct audit audit;
	int err;

	if (!expected || !canonical_span(expected->va, expected->size) ||
	    (expected->permission_mask & ~ALL_PERMISSIONS) ||
	    (expected->permissions & ~expected->permission_mask))
		return -EINVAL;
	err = init_audit(&audit, snapshot, owned_pa, owned_bytes, 0);
	if (err)
		return err;
	if (!span_contains(owned_pa, owned_bytes, expected->pa, expected->size))
		return -ERANGE;

	while (offset < expected->size) {
		xnu_boot_u64 pa, available, left = expected->size - offset;
		unsigned int permissions;

		err = lookup(&audit, expected->va + offset, &pa, &available, &permissions);
		if (err)
			return err;
		if (pa != expected->pa + offset)
			return -ERANGE;
		if ((permissions & expected->permission_mask) != expected->permissions)
			return -EPERM;
		offset += available < left ? available : left;
	}
	return 0;
}

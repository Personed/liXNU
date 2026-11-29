// SPDX-License-Identifier: GPL-2.0-only
/* Validation-only synthetic x86_64 page-table integration in a lease-backed VM. */
#include <linux/errno.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "bootkc_stage.h"
#include "bootkc_pte.h"
#include "x86_64_boot_ptd.h"
#include "x86_64_page_table_audit.h"
#include "x86_64_pte_placement.h"

#define HIGH_ALIAS 0xffffff8000000000ULL
#define TABLE_OFFSET 0x3000ULL
#define TABLE_PAGES 7ULL
#define TABLE_BYTES (TABLE_PAGES * XNU_X86_PTE_PAGE_BYTES)
#define BOOTSTRAP_BYTES 0x203000ULL
#define IMAGE_END_OFFSET (BOOTKC_IMAGE_OFFSET + BOOTKC_IMAGE_BYTES)
#define DATA_COPY_OFFSET 0x1e8000ULL
#define DATA_COPY_BYTES 0x9ff128ULL
#define DATA_VMSIZE 0xa00000ULL
#define LINKEDIT_COPY_OFFSET 0x3304000ULL
#define LINKEDIT_COPY_BYTES 0x00d74000ULL
#define PHYSICAL_BITS 46U
#define OUTER_HEADER_BYTES 0x188ULL
#define KERNEL_HEADER_OFFSET 0x2e8000ULL
#define KERNEL_HEADER_BYTES 0x1348ULL
#define FIXUPS_OFFSET 0x416b928ULL
#define FIXUPS_BYTES 0x8caaULL
#define PTE_PRESENT 1ULL
#define PTE_WRITE (1ULL << 1)
#define PTE_USER (1ULL << 2)
#define PTE_NX (1ULL << 63)
#define PTE_MALFORMED (1ULL << 52)
#define PTE_OUT_OF_WIDTH (1ULL << 46)
#define PAGE_SIZE_4K 4096ULL
#define LARGE_SIZE_2M (1ULL << 21)

struct pte_objects {
	struct xnu_x86_pte_object_span objects[13];
	struct xnu_x86_pte_placement_input input;
};

static void pte_objects_init(struct pte_objects *plan, u64 base, u64 bytes)
{
	u64 image = base + BOOTKC_IMAGE_OFFSET;
	u64 data = image + DATA_COPY_OFFSET;
	u64 linkedit = image + LINKEDIT_COPY_OFFSET;
	unsigned int n = 0;

	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ image, PAGE_SIZE_4K }, XNU_X86_PTE_OBJECT_COPY };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ image + 0x100000, PAGE_SIZE_4K }, XNU_X86_PTE_OBJECT_COPY };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ base + BOOTKC_IMAGE_OFFSET + 0x100000, OUTER_HEADER_BYTES },
		XNU_X86_PTE_OBJECT_HANDOFF };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ base + KERNEL_HEADER_OFFSET, KERNEL_HEADER_BYTES },
		XNU_X86_PTE_OBJECT_HANDOFF };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ base + FIXUPS_OFFSET, FIXUPS_BYTES }, XNU_X86_PTE_OBJECT_HANDOFF };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ data, DATA_COPY_BYTES }, XNU_X86_PTE_OBJECT_COPY };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ data + DATA_COPY_BYTES, DATA_VMSIZE - DATA_COPY_BYTES },
		XNU_X86_PTE_OBJECT_ZERO_FILL };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ linkedit, LINKEDIT_COPY_BYTES }, XNU_X86_PTE_OBJECT_COPY };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ base + IMAGE_END_OFFSET, BOOTSTRAP_BYTES },
		XNU_X86_PTE_OBJECT_BOOTSTRAP_ALLOC };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ image, BOOTKC_IMAGE_BYTES }, XNU_X86_PTE_OBJECT_BOOTKC_IMAGE };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ base, PAGE_SIZE_4K }, XNU_X86_PTE_OBJECT_BOOT_ARGS };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ base + PAGE_SIZE_4K, sizeof(struct xnu_x86_efi_memory_range) },
		XNU_X86_PTE_OBJECT_MEMORY_MAP };
	plan->objects[n++] = (struct xnu_x86_pte_object_span) {
		{ base + 2 * PAGE_SIZE_4K, 48 }, XNU_X86_PTE_OBJECT_DEVICE_TREE };
	plan->input = (struct xnu_x86_pte_placement_input) {
		.owned = { base, bytes },
		.early_table_region = { base + TABLE_OFFSET, TABLE_BYTES },
		.table_image = { base + TABLE_OFFSET, TABLE_BYTES },
		.root_pa = base + TABLE_OFFSET,
		.objects = plan->objects,
		.object_count = n,
	};
}

static int expect_placement_negative(const char *name,
				     struct xnu_x86_pte_placement_input *input,
				     int expected, unsigned int expected_conflict)
{
	unsigned int conflict = ~0U;
	int err;

	input->conflict_index = &conflict;
	err = xnu_x86_pte_validate_table_placement(input);
	input->conflict_index = NULL;
	if (err != expected || conflict != expected_conflict)
		return -EINVAL;
	pr_info("LIXNU_BOOT_PTE placement_negative name=%s result=%d conflict=%u\n",
		name, err, conflict);
	return 0;
}

int bootkc_pte_validate_placement(u64 base, u64 bytes, u64 generation)
{
	struct pte_objects *plan;
	struct xnu_x86_pte_placement_input valid;
	int err;

	plan = kzalloc(sizeof(*plan), GFP_KERNEL);
	if (!plan)
		return -ENOMEM;
	pte_objects_init(plan, base, bytes);
	valid = plan->input;
	err = xnu_x86_pte_validate_table_placement(&valid);
	if (err)
		goto out;
	pr_info("LIXNU_BOOT_PTE placement_validated pa=%#llx generation=%llu table_pa=%#llx bytes=%#llx\n",
		(unsigned long long)base, (unsigned long long)generation, (unsigned long long)valid.table_image.pa,
		(unsigned long long)valid.table_image.size);

	plan->input.table_image.pa = base;
	plan->input.early_table_region.pa = base;
	plan->input.root_pa = base;
	err = expect_placement_negative("boot-args", &plan->input, -EADDRINUSE, 10);
	if (err)
		goto out;
	plan->input = valid;
	plan->input.table_image.pa = base + PAGE_SIZE_4K;
	plan->input.early_table_region.pa = base + PAGE_SIZE_4K;
	plan->input.root_pa = base + PAGE_SIZE_4K;
	err = expect_placement_negative("memory-map", &plan->input, -EADDRINUSE, 11);
	if (err)
		goto out;
	plan->input = valid;
	plan->input.table_image.pa = base + KERNEL_HEADER_OFFSET;
	plan->input.early_table_region.pa = plan->input.table_image.pa;
	plan->input.root_pa = plan->input.table_image.pa;
	err = expect_placement_negative("handoff", &plan->input, -EADDRINUSE, 3);
	if (err)
		goto out;
	plan->input = valid;
	plan->input.table_image.pa = base + BOOTKC_IMAGE_OFFSET + DATA_COPY_OFFSET + 0x4000;
	plan->input.early_table_region.pa = plan->input.table_image.pa;
	plan->input.root_pa = plan->input.table_image.pa;
	err = expect_placement_negative("copy", &plan->input, -EADDRINUSE, 5);
	if (err)
		goto out;
	plan->input = valid;
	plan->input.table_image.pa = base + BOOTKC_IMAGE_OFFSET + 0xc00000;
	plan->input.early_table_region.pa = plan->input.table_image.pa;
	plan->input.root_pa = plan->input.table_image.pa;
	err = expect_placement_negative("bootkc-image", &plan->input, -EADDRINUSE, 9);
	if (err)
		goto out;
	plan->input = valid;
	plan->input.table_image.pa = base + IMAGE_END_OFFSET;
	plan->input.early_table_region.pa = plan->input.table_image.pa;
	plan->input.root_pa = plan->input.table_image.pa;
	err = expect_placement_negative("bootstrap", &plan->input, -EADDRINUSE, 8);
	if (err)
		goto out;
	plan->input = valid;
	plan->input.table_image.pa += TABLE_BYTES;
	plan->input.root_pa = plan->input.table_image.pa;
	err = expect_placement_negative("outside-region", &plan->input, -ERANGE, ~0U);
out:
	kfree(plan);
	return err;
}

static int check_mapping(const struct xnu_x86_page_table_snapshot *snapshot,
			 u64 base, u64 bytes, u64 va, u64 pa, u64 size,
			 unsigned int permissions, unsigned int mask)
{
	const struct xnu_x86_expected_mapping expected = {
		.va = va, .pa = pa, .size = size,
		.permissions = permissions, .permission_mask = mask,
	};

	return xnu_x86_page_table_check_mapping(snapshot, base, bytes, &expected);
}

static int expect_audit_error(const char *name,
			      const struct xnu_x86_page_table_snapshot *snapshot,
			      u64 base, u64 bytes, int expected)
{
	int err = xnu_x86_page_table_audit(snapshot, base, bytes);

	if (err != expected)
		return -EINVAL;
	pr_info("LIXNU_BOOT_PTE audit_negative name=%s result=%d\n", name, err);
	return 0;
}

static int expect_mapping_error(const char *name,
				const struct xnu_x86_page_table_snapshot *snapshot,
				u64 base, u64 bytes, u64 va, u64 pa, u64 size,
				unsigned int permissions, unsigned int mask,
				int expected)
{
	int err = check_mapping(snapshot, base, bytes, va, pa, size, permissions, mask);

	if (err != expected)
		return -EINVAL;
	pr_info("LIXNU_BOOT_PTE mapping_negative name=%s result=%d\n", name, err);
	return 0;
}

static int validate_byte_identity(void *memory, u64 base, u64 generation,
				  const struct xnu_x86_page_table_snapshot *snapshot,
				  u64 bytes)
{
	const struct firmware *firmware;
	u64 outer_pa = base + BOOTKC_IMAGE_OFFSET + 0x100000;
	u8 *image = (u8 *)memory + BOOTKC_IMAGE_OFFSET;
	u8 saved;
	int err;

	err = request_firmware_direct(&firmware, "lixnu/staged-bootkc.bin", NULL);
	if (err)
		return err;
	if (firmware->size != BOOTKC_IMAGE_BYTES) {
		err = -EINVAL;
		goto out;
	}
	if (memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES)) {
		err = -EIO;
		goto out;
	}
	saved = image[0x100000];
	image[0x100000] ^= 0xff;
	if (!memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES) ||
	    check_mapping(snapshot, base, bytes, HIGH_ALIAS + outer_pa, outer_pa,
			  PAGE_SIZE_4K, XNU_X86_PAGE_WRITE,
			  XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER)) {
		err = -EIO;
		goto out;
	}
	image[0x100000] = saved;
	if (memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES)) {
		err = -EIO;
		goto out;
	}
	pr_info("LIXNU_BOOT_PTE byte_identity pa=%#llx generation=%llu wrong_bytes=distinct_from_permissions\n",
		(unsigned long long)base, (unsigned long long)generation);
out:
	release_firmware(firmware);
	return err;
}

int test_validate_bootkc_ptes(void *memory, u64 base, u64 bytes,
			      u64 generation, const char *expected_sha256,
			      bool fail_after_write)
{
	const u64 table_pa = base + TABLE_OFFSET;
	const u64 outer_pa = base + BOOTKC_IMAGE_OFFSET + 0x100000;
	struct xnu_x86_page_table_snapshot snapshot;
	bool written = false;
	u64 *tables = (u64 *)((u8 *)memory + TABLE_OFFSET);
	u64 *copy, *ptd, *pt;
	u64 leaf, root_low, root_high;
	unsigned int i, outer_index;
	int err;

	err = test_stage_bootkc_digest(memory, base, bytes, &written, expected_sha256);
	if (err)
		return err;
	if (!written)
		return -EIO;

	memset(tables, 0, TABLE_BYTES);
	tables[0] = (table_pa + PAGE_SIZE_4K) | PTE_PRESENT | PTE_WRITE;
	tables[511] = tables[0];
	for (i = 0; i < 4; i++)
		tables[512 + i] = (table_pa + (2 + i) * PAGE_SIZE_4K) |
			PTE_PRESENT | PTE_WRITE;
	err = xnu_x86_boot_ptd_build(tables + 1024, XNU_X86_BOOT_PTD_ENTRIES,
				     base, bytes);
	if (err)
		return err;
	snapshot = (struct xnu_x86_page_table_snapshot) {
		.entries = tables, .size = TABLE_BYTES, .pa = table_pa,
		.root_pa = table_pa, .physical_bits = PHYSICAL_BITS,
	};
	err = xnu_x86_page_table_audit(&snapshot, base, bytes);
	if (err)
		return err;
	pr_info("LIXNU_BOOT_PTE audit_pass pa=%#llx generation=%llu root=%#llx\n",
		(unsigned long long)base, (unsigned long long)generation,
		(unsigned long long)table_pa);
	if (fail_after_write) {
		pr_info("LIXNU_BOOT_PTE cleanup_fault pa=%#llx generation=%llu stage=after-table-write\n",
			(unsigned long long)base, (unsigned long long)generation);
		return -EIO;
	}

	err = check_mapping(&snapshot, base, bytes, base, base, PAGE_SIZE_4K,
			    XNU_X86_PAGE_WRITE, XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER);
	if (!err)
		err = check_mapping(&snapshot, base, bytes, HIGH_ALIAS + base, base,
				    PAGE_SIZE_4K, XNU_X86_PAGE_WRITE,
				    XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER);
	if (!err)
		err = check_mapping(&snapshot, base, bytes, HIGH_ALIAS + outer_pa, outer_pa,
				    OUTER_HEADER_BYTES, XNU_X86_PAGE_WRITE,
				    XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER);
	if (!err)
		err = check_mapping(&snapshot, base, bytes,
				    HIGH_ALIAS + base + KERNEL_HEADER_OFFSET,
				    base + KERNEL_HEADER_OFFSET, KERNEL_HEADER_BYTES,
				    XNU_X86_PAGE_WRITE,
				    XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER);
	if (!err)
		err = check_mapping(&snapshot, base, bytes,
				    HIGH_ALIAS + base + FIXUPS_OFFSET,
				    base + FIXUPS_OFFSET, FIXUPS_BYTES, 0,
				    XNU_X86_PAGE_USER);
	if (!err)
		err = check_mapping(&snapshot, base, bytes,
				    HIGH_ALIAS + base + PAGE_SIZE_4K, base + PAGE_SIZE_4K,
				    sizeof(struct xnu_x86_efi_memory_range),
				    XNU_X86_PAGE_WRITE,
				    XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER);
	if (err)
		return err;
	pr_info("LIXNU_BOOT_PTE mappings_pass pa=%#llx generation=%llu aliases=low-high\n",
		(unsigned long long)base, (unsigned long long)generation);
	err = validate_byte_identity(memory, base, generation, &snapshot, bytes);
	if (err)
		return err;

	copy = kmemdup(tables, TABLE_BYTES, GFP_KERNEL);
	if (!copy)
		return -ENOMEM;
	ptd = tables + 1024;
	pt = tables + 3072;
	outer_index = outer_pa / LARGE_SIZE_2M;
	leaf = ptd[outer_index];
	root_low = tables[0];
	root_high = tables[511];

	ptd[outer_index] &= ~PTE_WRITE;
	err = expect_mapping_error("wrong-write", &snapshot, base, bytes,
				   HIGH_ALIAS + outer_pa, outer_pa, PAGE_SIZE_4K,
				   XNU_X86_PAGE_WRITE,
				   XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER, -EPERM);
	ptd[outer_index] = leaf;
	if (err)
		goto out;
	tables[0] |= PTE_USER;
	tables[512] |= PTE_USER;
	ptd[outer_index] = leaf | PTE_USER;
	err = check_mapping(&snapshot, base, bytes, outer_pa, outer_pa, PAGE_SIZE_4K,
			    XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER,
			    XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER);
	if (err)
		goto out;
	ptd[outer_index] &= ~PTE_USER;
	err = expect_mapping_error("wrong-user", &snapshot, base, bytes,
				   outer_pa, outer_pa, PAGE_SIZE_4K,
				   XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER,
				   XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER, -EPERM);
	memcpy(tables, copy, TABLE_BYTES);
	if (err)
		goto out;
	ptd[outer_index] |= PTE_NX;
	err = expect_mapping_error("wrong-nx", &snapshot, base, bytes,
				   HIGH_ALIAS + outer_pa, outer_pa, PAGE_SIZE_4K,
				   XNU_X86_PAGE_WRITE | XNU_X86_PAGE_EXEC,
				   XNU_X86_PAGE_WRITE | XNU_X86_PAGE_EXEC |
				   XNU_X86_PAGE_USER, -EPERM);
	ptd[outer_index] = leaf;
	if (err)
		goto out;
	ptd[outer_index] = base | PTE_PRESENT | PTE_WRITE | 0x80;
	err = expect_mapping_error("wrong-pa", &snapshot, base, bytes,
				   HIGH_ALIAS + outer_pa, outer_pa, PAGE_SIZE_4K,
				   XNU_X86_PAGE_WRITE,
				   XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER, -ERANGE);
	ptd[outer_index] = leaf;
	if (err)
		goto out;
	ptd[outer_index] = 0;
	err = expect_mapping_error("absent", &snapshot, base, bytes,
				   HIGH_ALIAS + outer_pa, outer_pa, PAGE_SIZE_4K,
				   XNU_X86_PAGE_WRITE,
				   XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER, -ENOENT);
	ptd[outer_index] = leaf;
	if (err)
		goto out;
	err = expect_mapping_error("noncanonical", &snapshot, base, bytes,
				   0x0000800000000000ULL, outer_pa, PAGE_SIZE_4K,
				   XNU_X86_PAGE_WRITE,
				   XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER, -EINVAL);
	if (err)
		goto out;

	ptd[outer_index] = leaf | PTE_MALFORMED;
	err = expect_audit_error("malformed", &snapshot, base, bytes, -ENOEXEC);
	ptd[outer_index] = leaf | PTE_OUT_OF_WIDTH;
	if (!err)
		err = expect_audit_error("out-of-width", &snapshot, base, bytes, -EOVERFLOW);
	ptd[outer_index] = ((base + bytes) | PTE_PRESENT | PTE_WRITE | 0x80);
	if (!err)
		err = expect_audit_error("out-of-owned", &snapshot, base, bytes, -ERANGE);
	ptd[outer_index] = leaf;
	if (err)
		goto out;
	ptd[0] = PTE_PRESENT | PTE_WRITE | 0x80;
	err = expect_audit_error("unowned-low", &snapshot, base, bytes, -ERANGE);
	memcpy(tables, copy, TABLE_BYTES);
	if (err)
		goto out;

	tables[0] = table_pa | PTE_PRESENT | PTE_WRITE;
	err = expect_audit_error("same-path-cycle", &snapshot, base, bytes, -ELOOP);
	tables[0] = root_low;
	if (err)
		goto out;
	ptd[base / LARGE_SIZE_2M + 1] =
		(table_pa + 6 * PAGE_SIZE_4K) | PTE_PRESENT | PTE_WRITE;
	pt[0] = base | PTE_PRESENT | PTE_WRITE;
	err = expect_audit_error("partial-leaf-overlap", &snapshot, base, bytes, -EADDRINUSE);
	memcpy(tables, copy, TABLE_BYTES);
	if (err)
		goto out;
	for (i = 0; i < 512; i++) {
		tables[i] = (table_pa + PAGE_SIZE_4K) | PTE_PRESENT | PTE_WRITE;
		tables[512 + i] = (table_pa + 2 * PAGE_SIZE_4K) | PTE_PRESENT | PTE_WRITE;
	}
	err = expect_audit_error("work-limit", &snapshot, base, bytes, -E2BIG);
	memcpy(tables, copy, TABLE_BYTES);
	if (err)
		goto out;
	err = xnu_x86_page_table_audit(&snapshot, base, bytes);
	if (err)
		goto out;
	if (!err && tables[0] == root_low && tables[511] == root_high)
		pr_info("LIXNU_BOOT_PTE mutation_checked pa=%#llx generation=%llu final_audit=pass exact_alias=accepted\n",
			(unsigned long long)base, (unsigned long long)generation);
out:
	kfree(copy);
	return err;
}

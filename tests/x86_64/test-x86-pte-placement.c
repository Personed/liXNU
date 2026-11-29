// SPDX-License-Identifier: APSL-2.0
#include "x86_64_pte_placement.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define OWNED_PA 0x02000000ULL
#define OWNED_BYTES 0x05000000ULL
#define IMAGE_PA (OWNED_PA + 0x00100000ULL)
#define IMAGE_BYTES 0x04078000ULL
#define REGION_PA (OWNED_PA + 0x00010000ULL)
#define TABLE_BYTES 0x00007000ULL
#define BOOTSTRAP_PA (IMAGE_PA + IMAGE_BYTES)
#define BOOTSTRAP_BYTES 0x00203000ULL

#define OBJECT_COUNT 10U

static const struct xnu_x86_pte_object_span base_objects[OBJECT_COUNT] = {
	{ { IMAGE_PA + 0x100000, 0x1000 }, XNU_X86_PTE_OBJECT_COPY },
	{ { IMAGE_PA + 0x300000, 0x2000 }, XNU_X86_PTE_OBJECT_ZERO_FILL },
	{ { IMAGE_PA + 0x200000, 64 }, XNU_X86_PTE_OBJECT_ENTRY_CODE },
	{ { OWNED_PA + 0x30000, 0x1000 }, XNU_X86_PTE_OBJECT_ENTRY_STACK },
	{ { OWNED_PA + 0xa000, 128 }, XNU_X86_PTE_OBJECT_HANDOFF },
	{ { BOOTSTRAP_PA, BOOTSTRAP_BYTES }, XNU_X86_PTE_OBJECT_BOOTSTRAP_ALLOC },
	{ { IMAGE_PA, IMAGE_BYTES }, XNU_X86_PTE_OBJECT_BOOTKC_IMAGE },
	{ { OWNED_PA, 0x1000 }, XNU_X86_PTE_OBJECT_BOOT_ARGS },
	{ { OWNED_PA + 0x1000, 48 }, XNU_X86_PTE_OBJECT_MEMORY_MAP },
	{ { OWNED_PA + 0x2000, 48 }, XNU_X86_PTE_OBJECT_DEVICE_TREE },
};

static void make_input(struct xnu_x86_pte_placement_input *input,
		       struct xnu_x86_pte_object_span *objects)
{
	memcpy(objects, base_objects, sizeof(base_objects));
	*input = (struct xnu_x86_pte_placement_input) {
		.owned = { OWNED_PA, OWNED_BYTES },
		.early_table_region = { REGION_PA, TABLE_BYTES },
		.table_image = { REGION_PA, TABLE_BYTES },
		.root_pa = REGION_PA,
		.objects = objects,
		.object_count = OBJECT_COUNT,
	};
}

static void expect_conflict(struct xnu_x86_pte_placement_input *input,
			    unsigned int index, int error)
{
	unsigned int conflict = 77;

	input->conflict_index = &conflict;
	assert(xnu_x86_pte_validate_table_placement(input) == error);
	assert(conflict == index);
	input->conflict_index = 0;
}

static void test_positive_identity_and_mutation(void)
{
	struct xnu_x86_pte_object_span objects[OBJECT_COUNT];
	struct xnu_x86_pte_object_span identity_object;
	struct xnu_x86_pte_placement_input input;

	make_input(&input, objects);
	assert(xnu_x86_pte_validate_table_placement(&input) == 0);

	/* Mutating any modeled object after validation requires validation again. */
	objects[0].span.pa = REGION_PA;
	objects[0].span.size = TABLE_BYTES;
	expect_conflict(&input, 0, -EADDRINUSE);

	struct xnu_x86_pte_object_span identity_objects[2];

	identity_object = (struct xnu_x86_pte_object_span) {
		.span = { REGION_PA, TABLE_BYTES },
		.kind = XNU_X86_PTE_OBJECT_BOOTSTRAP_ALLOC,
	};
	identity_objects[0] = identity_object;
	identity_objects[1] = base_objects[6];
	input.objects = identity_objects;
	input.object_count = 2;
	input.identity = input.table_image;
	assert(xnu_x86_pte_validate_table_placement(&input) == -EINVAL);

	input.early_table_region.pa = BOOTSTRAP_PA;
	input.table_image.pa = BOOTSTRAP_PA;
	input.root_pa = BOOTSTRAP_PA;
	input.identity = input.table_image;
	identity_objects[0].span = input.table_image;
	input.object_count = 1;
	assert(xnu_x86_pte_validate_table_placement(&input) == -EINVAL);
	input.object_count = 2;
	assert(xnu_x86_pte_validate_table_placement(&input) == 0);

	identity_objects[0].span.pa += 0x1000;
	expect_conflict(&input, 0, -EADDRINUSE);

	identity_objects[0].span = input.table_image;
	identity_objects[0].kind = XNU_X86_PTE_OBJECT_BOOTKC_IMAGE;
	expect_conflict(&input, 0, -EADDRINUSE);
}

static void test_object_overlap_negatives(void)
{
	struct xnu_x86_pte_object_span objects[OBJECT_COUNT];
	struct xnu_x86_pte_placement_input input;

	/* Copy and zero-fill are checked before the containing image object. */
	make_input(&input, objects);
	input.early_table_region.pa = IMAGE_PA + 0x100000;
	input.table_image.pa = IMAGE_PA + 0x100000;
	input.root_pa = input.table_image.pa;
	expect_conflict(&input, 0, -EADDRINUSE);

	make_input(&input, objects);
	input.early_table_region.pa = IMAGE_PA + 0x300000;
	input.table_image.pa = IMAGE_PA + 0x300000;
	input.root_pa = input.table_image.pa;
	expect_conflict(&input, 1, -EADDRINUSE);

	make_input(&input, objects);
	input.early_table_region.pa = OWNED_PA + 0xa000;
	input.table_image.pa = OWNED_PA + 0xa000;
	input.root_pa = input.table_image.pa;
	expect_conflict(&input, 4, -EADDRINUSE);

	make_input(&input, objects);
	input.early_table_region.pa = BOOTSTRAP_PA;
	input.table_image.pa = BOOTSTRAP_PA;
	input.root_pa = input.table_image.pa;
	expect_conflict(&input, 5, -EADDRINUSE);

	make_input(&input, objects);
	input.early_table_region.pa = IMAGE_PA;
	input.table_image.pa = IMAGE_PA;
	input.root_pa = input.table_image.pa;
	expect_conflict(&input, 6, -EADDRINUSE);

	make_input(&input, objects);
	input.early_table_region.pa = OWNED_PA;
	input.table_image.pa = OWNED_PA;
	input.root_pa = input.table_image.pa;
	expect_conflict(&input, 7, -EADDRINUSE);

	make_input(&input, objects);
	input.early_table_region.pa = OWNED_PA + 0x1000;
	input.table_image.pa = OWNED_PA + 0x1000;
	input.root_pa = input.table_image.pa;
	expect_conflict(&input, 8, -EADDRINUSE);

	make_input(&input, objects);
	input.early_table_region.pa = OWNED_PA + 0x2000;
	input.table_image.pa = OWNED_PA + 0x2000;
	input.root_pa = input.table_image.pa;
	expect_conflict(&input, 9, -EADDRINUSE);
}


static void test_final_rebase_validation(void)
{
	struct xnu_x86_pte_object_span objects[OBJECT_COUNT];
	struct xnu_x86_pte_placement_input input;
	size_t i;

	make_input(&input, objects);
	for (i = 0; i < input.object_count; i++)
		objects[i].span.pa -= OWNED_PA;
	input.owned.pa = 0;
	input.early_table_region.pa -= OWNED_PA;
	input.table_image.pa -= OWNED_PA;
	input.root_pa -= OWNED_PA;
	assert(xnu_x86_pte_validate_table_placement(&input) == 0);

	/* Template success is not evidence: validate again after the single rebase. */
	for (i = 0; i < input.object_count; i++)
		objects[i].span.pa += OWNED_PA;
	input.owned.pa = OWNED_PA;
	input.early_table_region.pa += OWNED_PA;
	input.table_image.pa += OWNED_PA;
	input.root_pa += OWNED_PA;
	assert(xnu_x86_pte_validate_table_placement(&input) == 0);

	input.table_image.pa += 0x1000;
	input.root_pa += 0x1000;
	assert(xnu_x86_pte_validate_table_placement(&input) == -ERANGE);
}

static void test_containment_and_format_negatives(void)
{
	struct xnu_x86_pte_object_span objects[OBJECT_COUNT];
	struct xnu_x86_pte_placement_input input;
	unsigned int conflict;

	make_input(&input, objects);
	input.table_image.pa += 0x1000;
	assert(xnu_x86_pte_validate_table_placement(&input) == -ERANGE);

	make_input(&input, objects);
	input.table_image.pa = REGION_PA + 0x10000;
	input.root_pa = input.table_image.pa;
	assert(xnu_x86_pte_validate_table_placement(&input) == -ERANGE);

	make_input(&input, objects);
	input.early_table_region.size += 0x1000;
	objects[4].span.pa = REGION_PA + TABLE_BYTES;
	objects[4].span.size = 128;
	expect_conflict(&input, 4, -EADDRINUSE);

	make_input(&input, objects);
	input.early_table_region.pa = OWNED_PA - 0x1000;
	input.table_image.pa = input.early_table_region.pa;
	input.root_pa = input.table_image.pa;
	assert(xnu_x86_pte_validate_table_placement(&input) == -ERANGE);

	make_input(&input, objects);
	objects[0].span.pa = OWNED_PA + OWNED_BYTES;
	conflict = 99;
	input.conflict_index = &conflict;
	assert(xnu_x86_pte_validate_table_placement(&input) == -ERANGE);
	assert(conflict == 0);

	make_input(&input, objects);
	input.table_image.pa += 0x100;
	input.root_pa = input.table_image.pa;
	assert(xnu_x86_pte_validate_table_placement(&input) == -EINVAL);

	make_input(&input, objects);
	objects[0].span.size = 0;
	assert(xnu_x86_pte_validate_table_placement(&input) == -EINVAL);

	make_input(&input, objects);
	input.identity = input.early_table_region;
	input.identity.size = TABLE_BYTES + XNU_X86_PTE_PAGE_BYTES;
	assert(xnu_x86_pte_validate_table_placement(&input) == -EINVAL);

	make_input(&input, objects);
	input.root_pa += TABLE_BYTES;
	assert(xnu_x86_pte_validate_table_placement(&input) == -ERANGE);

	/* A wrapped root end must not make a root just after the image valid. */
	input = (struct xnu_x86_pte_placement_input) {
		.owned = { ~0ULL - 0x2fff, 0x2000 },
		.early_table_region = { ~0ULL - 0x2fff, 0x2000 },
		.table_image = { ~0ULL - 0x2fff, 0x2000 },
		.root_pa = ~0ULL - 0xfff,
	};
	assert(xnu_x86_pte_validate_table_placement(&input) == -ERANGE);
}

int main(void)
{
	test_positive_identity_and_mutation();
	test_object_overlap_negatives();
	test_final_rebase_validation();
	test_containment_and_format_negatives();
	puts("xnu x86 synthetic page-table placement fixtures passed");
	return 0;
}

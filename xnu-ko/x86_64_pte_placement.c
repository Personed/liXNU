/* SPDX-License-Identifier: APSL-2.0 */
#include "x86_64_pte_placement.h"

#ifdef __KERNEL__
#include <linux/errno.h>
#else
#include <errno.h>
#endif

static int span_valid(struct xnu_x86_pte_span span)
{
	return span.size != 0 && span.pa <= ~0ULL - span.size;
}

static int span_aligned(struct xnu_x86_pte_span span)
{
	return !((span.pa | span.size) & (XNU_X86_PTE_PAGE_BYTES - 1));
}

static int span_contains(struct xnu_x86_pte_span outer,
			 struct xnu_x86_pte_span inner)
{
	return inner.pa >= outer.pa &&
	       inner.pa + inner.size <= outer.pa + outer.size;
}

static int span_overlaps(struct xnu_x86_pte_span first,
			 struct xnu_x86_pte_span second)
{
	return first.pa < second.pa + second.size &&
	       second.pa < first.pa + first.size;
}

static int span_equal(struct xnu_x86_pte_span first,
		      struct xnu_x86_pte_span second)
{
	return first.pa == second.pa && first.size == second.size;
}

int xnu_x86_pte_validate_table_placement(
	const struct xnu_x86_pte_placement_input *input)
{
	size_t i;
	int saw_bootkc_image = 0;
	int identity_after_images = 1;

	if (!input || (input->object_count && !input->objects) ||
	    input->object_count > (size_t)~0U)
		return -EINVAL;
	if (input->conflict_index)
		*input->conflict_index = ~0U;

	if (!span_valid(input->owned) || !span_aligned(input->owned) ||
	    !span_valid(input->early_table_region) ||
	    !span_aligned(input->early_table_region) ||
	    !span_valid(input->table_image) ||
	    !span_aligned(input->table_image) ||
	    (input->root_pa & (XNU_X86_PTE_PAGE_BYTES - 1)))
		return -EINVAL;

	if (!span_contains(input->owned, input->early_table_region) ||
	    !span_contains(input->early_table_region, input->table_image) ||
	    input->root_pa < input->table_image.pa ||
	    input->root_pa - input->table_image.pa >
	    input->table_image.size - XNU_X86_PTE_PAGE_BYTES)
		return -ERANGE;

	if (input->identity.size != 0 &&
	    (!span_valid(input->identity) ||
	     !span_equal(input->identity, input->table_image) ||
	     !span_contains(input->owned, input->identity)))
		return -EINVAL;

	for (i = 0; i < input->object_count; i++) {
		const struct xnu_x86_pte_object_span *object = &input->objects[i];
		int identity_overlap;

		if (!span_valid(object->span) ||
		    object->kind >= XNU_X86_PTE_OBJECT_KIND_COUNT)
			return -EINVAL;
		if (!span_contains(input->owned, object->span)) {
			if (input->conflict_index)
				*input->conflict_index = i;
			return -ERANGE;
		}
		if (object->kind == XNU_X86_PTE_OBJECT_BOOTKC_IMAGE) {
			saw_bootkc_image = 1;
			if (input->identity.size != 0 &&
			    input->identity.pa < object->span.pa + object->span.size)
				identity_after_images = 0;
		}

		identity_overlap = input->identity.size != 0 &&
			object->kind == XNU_X86_PTE_OBJECT_BOOTSTRAP_ALLOC &&
			span_equal(object->span, input->identity) &&
			span_equal(input->table_image, input->identity);
		if (!identity_overlap &&
		    (span_overlaps(input->early_table_region, object->span) ||
		     span_overlaps(input->table_image, object->span))) {
			if (input->conflict_index)
				*input->conflict_index = i;
			return -EADDRINUSE;
		}
	}
	if (input->identity.size != 0 &&
	    (!saw_bootkc_image || !identity_after_images))
		return -EINVAL;
	return 0;
}

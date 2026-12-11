// SPDX-License-Identifier: APSL-2.0
#include "x86_64_boot_kc.h"

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/sort.h>
#include <linux/string.h>
#else
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#endif

/* Pinned XNU's vm_param.h, MakeInc.def, boot.h and Mach-O loader.h. */
#define STATIC_ALIAS_BASE 0xffffff8000000000ULL
#define STATIC_IMAGE_PA 0x00100000ULL
#define MAX_BOOT_PA 0xffffffffULL
#define BOOT_ARGS_KC_REVISION 1U
#define MACH_HEADER_64_BYTES 32ULL

static int expected_span(struct xnu_x86_expected_mapping *mapping,
			 const struct xnu_x86_boot_args *args,
			 xnu_boot_u64 vmaddr, xnu_boot_u64 bytes,
			 unsigned int permissions)
{
	xnu_boot_u64 pa, end = (xnu_boot_u64)args->kaddr + args->ksize;

	if (vmaddr < STATIC_ALIAS_BASE ||
	    vmaddr - STATIC_ALIAS_BASE > MAX_BOOT_PA - args->kslide)
		return -ERANGE;
	pa = vmaddr - STATIC_ALIAS_BASE + args->kslide;
	if (pa < args->kaddr || pa >= end || bytes > end - pa)
		return -ERANGE;
	*mapping = (struct xnu_x86_expected_mapping) {
		.va = STATIC_ALIAS_BASE | pa,
		.pa = pa,
		.size = bytes,
		.permissions = permissions,
		.permission_mask = permissions | XNU_X86_PAGE_USER,
	};
	return 0;
}

int xnu_x86_boot_kc_validate(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr)
{
	const unsigned int flags = XNU_MACHO_X86_64_IS_FILESET |
				   XNU_MACHO_X86_64_HAS_KERNEL_ENTRY |
				   XNU_MACHO_X86_64_KERNEL_FIRST_CMD_SEGMENT;
	const struct xnu_macho_x86_64_fixup_extent *fixups;
	const struct xnu_macho_x86_64_segment *first;
	struct xnu_x86_expected_mapping mappings[3];
	xnu_boot_u64 kernel_header, delta;
	unsigned int i;
	int err;

	if (!snapshot || !fileset)
		return -EINVAL;
	err = xnu_x86_boot_layout_validate(args, layout);
	if (err)
		return err;
	fixups = &fileset->fileset_fixups;
	if (args->Revision != BOOT_ARGS_KC_REVISION ||
	    (fileset->inspection_flags & flags) != flags ||
	    !fixups->datasize || fileset->kernel_entry_fixups.datasize)
		return -EOPNOTSUPP;
	if (!args->KC_hdrs_vaddr || args->KC_hdrs_vaddr > MAX_BOOT_PA ||
	    (args->kslide && STATIC_IMAGE_PA + args->kslide != args->kaddr))
		return -ERANGE;

	/* XNU obtains the outer slide from the mapped __TEXT header. */
	err = expected_span(&mappings[0], args, outer_text_vmaddr,
			    MACH_HEADER_64_BYTES + fileset->load_command_bytes,
			    XNU_X86_PAGE_WRITE);
	if (err)
		return err;
	if (mappings[0].pa != args->KC_hdrs_vaddr)
		return -ERANGE;

	/* The first embedded command is a segment describing the inner header. */
	first = &fileset->segments[0];
	kernel_header = MACH_HEADER_64_BYTES + fileset->kernel_entry_sizeofcmds;
	if (!fileset->kernel_entry_segment_count ||
	    first->vmaddr != fileset->kernel_entry_vmaddr ||
	    first->fileoff != fileset->kernel_entry_fileoff ||
	    kernel_header > first->filesize || kernel_header > first->vmsize)
		return -ENOEXEC;
	err = expected_span(&mappings[1], args, first->vmaddr, kernel_header,
			    XNU_X86_PAGE_WRITE);
	if (err)
		return err;

	/* Use the LINKEDIT-relative delta, never dataoff relative to __TEXT. */
	if (fixups->dataoff < fixups->linkedit_fileoff)
		return -ENOEXEC;
	delta = fixups->dataoff - fixups->linkedit_fileoff;
	if (delta > fixups->linkedit_filesize ||
	    fixups->datasize > fixups->linkedit_filesize - delta ||
	    delta > fixups->linkedit_vmsize ||
	    fixups->datasize > fixups->linkedit_vmsize - delta ||
	    delta > ~(xnu_boot_u64)0 - fixups->linkedit_vmaddr)
		return -ENOEXEC;
	err = expected_span(&mappings[2], args, fixups->linkedit_vmaddr + delta,
			    fixups->datasize, 0);
	if (err)
		return err;

	for (i = 0; i < sizeof(mappings) / sizeof(mappings[0]); i++) {
		err = xnu_x86_page_table_check_mapping(snapshot, layout->carveout_pa,
						       layout->carveout_size,
						       &mappings[i]);
		if (err)
			return err;
	}
	return 0;
}

static int buffers_overlap(const void *a, unsigned long a_size,
			   const void *b, unsigned long b_size)
{
	unsigned long ap = (unsigned long)a, bp = (unsigned long)b;

	if (!a_size || !b_size)
		return 0;
	return ap <= bp ? bp - ap < a_size : ap - bp < b_size;
}

static xnu_boot_u32 read_boot_u32le(const unsigned char *p)
{
	return (xnu_boot_u32)p[0] | (xnu_boot_u32)p[1] << 8 |
	       (xnu_boot_u32)p[2] << 16 | (xnu_boot_u32)p[3] << 24;
}

static xnu_boot_u16 read_boot_u16le(const unsigned char *p)
{
	return (xnu_boot_u16)p[0] | (xnu_boot_u16)p[1] << 8;
}

static xnu_boot_u64 read_boot_u64le(const unsigned char *p)
{
	return (xnu_boot_u64)read_boot_u32le(p) |
	       (xnu_boot_u64)read_boot_u32le(p + 4U) << 32;
}

static void write_boot_u32le(unsigned char *p, xnu_boot_u32 value)
{
	unsigned int i;

	for (i = 0; i < 4U; i++)
		p[i] = (unsigned char)(value >> (i * 8U));
}

static void write_boot_u64le(unsigned char *p, xnu_boot_u64 value)
{
	write_boot_u32le(p, (xnu_boot_u32)value);
	write_boot_u32le(p + 4U, (xnu_boot_u32)(value >> 32));
}

static int ranges_overlap_u64(xnu_boot_u64 a, xnu_boot_u64 a_size,
			      xnu_boot_u64 b, xnu_boot_u64 b_size)
{
	if (!a_size || !b_size)
		return 0;
	return a <= b ? b - a < a_size : a - b < b_size;
}

/* LC_DYSYMTAB local-reloc r_address is a signed displacement from the
 * first writable outer segment. Its high bit is not the scattered marker in
 * this table context. */
static int local_reloc_target_pa(xnu_boot_u64 writable_base,
				 xnu_boot_u32 raw_address,
				 xnu_boot_u64 *target_pa)
{
	xnu_boot_u64 magnitude;

	if (raw_address & 0x80000000U) {
		magnitude = (xnu_boot_u64)(~raw_address) + 1ULL;
		if (writable_base < magnitude)
			return -ERANGE;
		*target_pa = writable_base - magnitude;
		return 0;
	}
	if (writable_base > MAX_BOOT_PA - raw_address)
		return -ERANGE;
	*target_pa = writable_base + raw_address;
	return 0;
}

static void swap_local_reloc_targets(
	struct xnu_x86_boot_kc_local_reloc_target *a,
	struct xnu_x86_boot_kc_local_reloc_target *b)
{
	struct xnu_x86_boot_kc_local_reloc_target tmp = *a;

	*a = *b;
	*b = tmp;
}

static void sift_local_reloc_targets(
	struct xnu_x86_boot_kc_local_reloc_target *targets,
	unsigned int root, unsigned int end)
{
	while (root <= end / 2U) {
		unsigned int child = root * 2U + 1U;

		if (child > end)
			return;
		if (child < end && targets[child].file_offset <
		    targets[child + 1U].file_offset)
			child++;
		if (targets[root].file_offset >= targets[child].file_offset)
			return;
		swap_local_reloc_targets(&targets[root], &targets[child]);
		root = child;
	}
}

static void sort_local_reloc_targets(
	struct xnu_x86_boot_kc_local_reloc_target *targets,
	unsigned int count)
{
	unsigned int start, end;

	if (count < 2U)
		return;
	start = (count - 2U) / 2U + 1U;
	while (start) {
		start--;
		sift_local_reloc_targets(targets, start, count - 1U);
	}
	end = count - 1U;
	while (end) {
		swap_local_reloc_targets(&targets[0], &targets[end]);
		end--;
		sift_local_reloc_targets(targets, 0, end);
	}
}

static int local_reloc_target_overlaps(
	const struct xnu_x86_boot_kc_local_reloc_target *targets,
	unsigned int count, xnu_boot_u64 start, xnu_boot_u64 width)
{
	xnu_boot_u64 end = start + width;
	unsigned int low = 0, high = count;

	while (low < high) {
		unsigned int middle = low + (high - low) / 2U;

		if (targets[middle].file_offset < end)
			low = middle + 1U;
		else
			high = middle;
	}
	return low && targets[low - 1U].file_offset +
	       targets[low - 1U].width > start;
}

static int segment_name_is(const struct xnu_macho_x86_64_segment *segment,
			   const char *name)
{
	unsigned int i;

	for (i = 0; i < sizeof(segment->name); i++) {
		unsigned char expected = name[i] ? (unsigned char)name[i] : 0;

		if (segment->name[i] != expected)
			return 0;
		if (!expected)
			return 1;
	}
	return 1;
}

static int audit_outer_chain_targets(
	const unsigned char *collection, unsigned long collection_size,
	const struct xnu_macho_x86_64_fixup_extent *fixups,
	const struct xnu_macho_x86_64_segment *segments,
	unsigned int segment_count,
	const struct xnu_x86_boot_kc_local_reloc_target *targets,
	unsigned int target_count)
{
	const unsigned char *payload, *starts;
	xnu_boot_u32 starts_offset, imports_offset, symbols_offset;
	xnu_boot_u32 starts_segment_count, table_size;
	xnu_boot_u32 version, imports_count, imports_format, symbols_format;
	unsigned long starts_size, starts_end;
	xnu_boot_u64 text_vmaddr = 0;
	unsigned int i, text_count = 0, records_count = 0;

	if (!fixups->datasize)
		return 0;
	if (fixups->dataoff > collection_size ||
	    fixups->datasize > collection_size - fixups->dataoff ||
	    fixups->datasize < 28U)
		return -ENOEXEC;
	payload = collection + fixups->dataoff;
	version = read_boot_u32le(payload);
	starts_offset = read_boot_u32le(payload + 4U);
	imports_offset = read_boot_u32le(payload + 8U);
	symbols_offset = read_boot_u32le(payload + 12U);
	imports_count = read_boot_u32le(payload + 16U);
	imports_format = read_boot_u32le(payload + 20U);
	symbols_format = read_boot_u32le(payload + 24U);
	if (version || imports_count || symbols_format || imports_format > 3U)
		return -EOPNOTSUPP;
	if (starts_offset < 28U || (starts_offset & 3U) ||
	    starts_offset > fixups->datasize ||
	    fixups->datasize - starts_offset < 4U ||
	    imports_offset > fixups->datasize || symbols_offset > fixups->datasize ||
	    ((imports_offset || symbols_offset) &&
	     (starts_offset > imports_offset || imports_offset > symbols_offset)))
		return -ENOEXEC;
	starts_end = imports_offset ? imports_offset : fixups->datasize;
	if (starts_offset > starts_end)
		return -ENOEXEC;
	starts_size = starts_end - starts_offset;
	starts = payload + starts_offset;
	starts_segment_count = read_boot_u32le(starts);
	if (starts_segment_count != segment_count ||
	    starts_segment_count > (~0U - 4U) / 4U)
		return -ENOEXEC;
	table_size = 4U + starts_segment_count * 4U;
	if (starts_size < table_size)
		return -ENOEXEC;
	for (i = 0; i < segment_count; i++) {
		if (segment_name_is(&segments[i], "__TEXT")) {
			text_vmaddr = segments[i].vmaddr;
			text_count++;
		}
	}
	if (text_count != 1U)
		return -ENOEXEC;

	for (i = 0; i < segment_count; i++) {
		xnu_boot_u32 record_offset = read_boot_u32le(starts + 4U + i * 4U);
		const unsigned char *record;
		xnu_boot_u32 record_size;
		xnu_boot_u16 page_size, pointer_format, page_count;
		xnu_boot_u64 segment_offset, pages_in_segment;
		unsigned int j;

		if (!record_offset)
			continue;
		if ((record_offset & 1U) || record_offset < table_size ||
		    record_offset > starts_size || starts_size - record_offset < 22U)
			return -ENOEXEC;
		record = starts + record_offset;
		record_size = read_boot_u32le(record);
		page_size = read_boot_u16le(record + 4U);
		pointer_format = read_boot_u16le(record + 6U);
		segment_offset = read_boot_u64le(record + 8U);
		page_count = read_boot_u16le(record + 20U);
		if (record_size < 22U + (xnu_boot_u32)page_count * 2U ||
		    (record_size & 1U) || record_size > starts_size - record_offset)
			return -ENOEXEC;
		if (pointer_format != 11U ||
		    (page_size != 0x1000U && page_size != 0x4000U))
			return -EOPNOTSUPP;
		if (!page_count || !segments[i].vmsize ||
		    segment_offset != segments[i].vmaddr - text_vmaddr ||
		    segments[i].filesize > segments[i].vmsize ||
		    segments[i].fileoff > collection_size ||
		    segments[i].filesize > collection_size - segments[i].fileoff)
			return -ENOEXEC;
		pages_in_segment = segments[i].vmsize / page_size +
			(segments[i].vmsize % page_size != 0);
		if (page_count > pages_in_segment)
			return -ENOEXEC;
		for (j = 0; j < i; j++) {
			xnu_boot_u32 previous_offset =
				read_boot_u32le(starts + 4U + j * 4U);
			xnu_boot_u32 previous_size;

			if (!previous_offset)
				continue;
			previous_size = read_boot_u32le(starts + previous_offset);
			if (record_offset < previous_offset + previous_size &&
			    previous_offset < record_offset + record_size)
				return -ENOEXEC;
		}
		records_count++;
		{
			xnu_boot_u64 previous_word_end = 0;
			unsigned int page;

			for (page = 0; page < page_count; page++) {
				xnu_boot_u16 start = read_boot_u16le(
					record + 22U + page * 2U);
				xnu_boot_u64 page_base, page_end, word_offset;

				if (start == 0xffffU)
					continue;
				if (start & 0x8000U)
					return -EOPNOTSUPP;
				if (start >= page_size)
					return -ENOEXEC;
				page_base = (xnu_boot_u64)page * page_size;
				page_end = page_base + page_size;
				word_offset = page_base + start;
				for (;;) {
					xnu_boot_u64 word_end = word_offset + 8U;
					xnu_boot_u64 file_offset;
					xnu_boot_u64 next;

					if (word_offset >= page_end ||
					    word_end > segments[i].filesize ||
					    word_offset < previous_word_end)
						return -ENOEXEC;
					file_offset = segments[i].fileoff + word_offset;
					if (local_reloc_target_overlaps(targets, target_count,
								file_offset, 8U))
						return -ENOEXEC;
					previous_word_end = word_end;
					next = (read_boot_u64le(collection + file_offset) >> 51) &
						0xfffU;
					if (!next)
						break;
					if (word_end > page_end ||
					    next >= page_end - word_offset)
						return -ENOEXEC;
					word_offset += next;
				}
			}
		}
	}
	return records_count ? 0 : -ENOEXEC;
}

static int compare_segment_vmaddr(const void *a, const void *b)
{
	const struct xnu_macho_x86_64_segment *left = a, *right = b;

	if (left->vmaddr < right->vmaddr)
		return -1;
	return left->vmaddr > right->vmaddr;
}

static int zero_filled(const unsigned char *data, unsigned long bytes)
{
#ifdef __KERNEL__
	return !memchr_inv(data, 0, bytes);
#else
	while (bytes--)
		if (*data++)
			return 0;
	return 1;
#endif
}

static int verify_staged(
	const struct xnu_x86_boot_args *args,
	const void *collection, unsigned long collection_size,
	const void *image, unsigned long image_size,
	struct xnu_macho_x86_64_segment *scratch, unsigned int capacity,
	int check_zero_gaps)
{
	const unsigned char *source = collection, *staged = image;
	static const unsigned char text_name[16] = "__TEXT";
	struct xnu_x86_expected_mapping mapping;
	unsigned long scratch_bytes, checked_end = 0;
	xnu_boot_u64 header_bytes;
	unsigned int count, i, j, header_count = 0, text_count = 0;
	int err;

	if (!args || !source || !staged || !scratch || !capacity ||
	    capacity > XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS)
		return -EINVAL;
	err = xnu_x86_boot_args_validate(args);
	if (err)
		return err;
	if (args->Revision != BOOT_ARGS_KC_REVISION || !args->KC_hdrs_vaddr)
		return -EOPNOTSUPP;
	if (!collection_size || image_size != args->ksize)
		return -EINVAL;
	scratch_bytes = (unsigned long)capacity * sizeof(*scratch);
	if (buffers_overlap(source, collection_size, staged, image_size) ||
	    buffers_overlap(scratch, scratch_bytes, source, collection_size) ||
	    buffers_overlap(scratch, scratch_bytes, staged, image_size) ||
	    buffers_overlap(scratch, scratch_bytes, args, sizeof(*args)))
		return -EINVAL;
	err = xnu_macho_x86_64_inspect_outer_segments(source, collection_size,
						     scratch, capacity, &count);
	if (err)
		return err;
	if (!count)
		return -ENOEXEC;
	if (check_zero_gaps) {
#ifdef __KERNEL__
		sort(scratch, count, sizeof(*scratch), compare_segment_vmaddr, NULL);
#else
		qsort(scratch, count, sizeof(*scratch), compare_segment_vmaddr);
#endif
	}
	/* The parser has already bounded this header and its load commands. */
	header_bytes = MACH_HEADER_64_BYTES + (xnu_boot_u64)source[20] +
		       ((xnu_boot_u64)source[21] << 8) +
		       ((xnu_boot_u64)source[22] << 16) +
		       ((xnu_boot_u64)source[23] << 24);
	for (i = 0; i < count; i++) {
		const struct xnu_macho_x86_64_segment *seg = &scratch[i];
		unsigned long offset;
		int is_text = !memcmp(seg->name, text_name, sizeof(text_name));

		if (is_text)
			text_count++;
		if (seg->filesize > seg->vmsize)
			return -EOPNOTSUPP;
		if (!seg->vmsize)
			continue;
		err = expected_span(&mapping, args, seg->vmaddr, seg->vmsize, 0);
		if (err)
			return err;
		if (is_text && !seg->fileoff && seg->filesize >= header_bytes &&
		    mapping.pa == args->KC_hdrs_vaddr)
			header_count++;
		/* Do not accept conflicting source or destination ownership. */
		for (j = 0; j < i; j++) {
			const struct xnu_macho_x86_64_segment *prev = &scratch[j];

			if (prev->vmsize && seg->vmaddr < prev->vmaddr + prev->vmsize &&
			    prev->vmaddr < seg->vmaddr + seg->vmsize)
				return -ENOEXEC;
			if (seg->filesize && prev->filesize &&
			    seg->fileoff < prev->fileoff + prev->filesize &&
			    prev->fileoff < seg->fileoff + seg->filesize)
				return -ENOEXEC;
		}
		offset = mapping.pa - args->kaddr;
		if (memcmp(staged + offset,
			   source + (unsigned long)seg->fileoff,
			   (unsigned long)seg->filesize))
			return -EBADMSG;
		if (!zero_filled(staged + offset + (unsigned long)seg->filesize,
				 (unsigned long)(seg->vmsize - seg->filesize)))
			return -EBADMSG;
		if (check_zero_gaps) {
			/* Sorted, nonoverlapping spans leave only gap bytes here. */
			if (!zero_filled(staged + checked_end, offset - checked_end))
				return -EBADMSG;
			checked_end = offset + (unsigned long)seg->vmsize;
		}
	}
	if (header_count != 1 || text_count != 1)
		return -ENOEXEC;
	if (check_zero_gaps && !zero_filled(staged + checked_end, image_size - checked_end))
		return -EBADMSG;
	return 0;
}

int xnu_x86_boot_kc_verify_staged(
	const struct xnu_x86_boot_args *args,
	const void *collection, unsigned long collection_size,
	const void *image, unsigned long image_size,
	struct xnu_macho_x86_64_segment *scratch, unsigned int capacity)
{
	return verify_staged(args, collection, collection_size, image, image_size,
			     scratch, capacity, 0);
}

int xnu_x86_boot_kc_verify_staged_image(
	const struct xnu_x86_boot_args *args,
	const void *collection, unsigned long collection_size,
	const void *image, unsigned long image_size,
	struct xnu_macho_x86_64_segment *scratch, unsigned int capacity)
{
	return verify_staged(args, collection, collection_size, image, image_size,
			     scratch, capacity, 1);
}

int xnu_x86_boot_kc_preflight_local_relocations(
	const struct xnu_x86_boot_args *args,
	const struct xnu_macho_x86_64_info *fileset,
	const struct xnu_macho_x86_64_segment *outer_segments,
	unsigned int outer_segment_count,
	const void *collection, unsigned long collection_size,
	const void *staged_image, unsigned long staged_image_size,
	struct xnu_x86_boot_kc_local_reloc_target *target_scratch,
	unsigned int target_capacity,
	struct xnu_x86_boot_kc_local_reloc_audit *audit)
{
	const unsigned char *source = collection, *staged = staged_image;
	const struct xnu_macho_x86_64_local_reloc_extent *relocs;
	const struct xnu_macho_x86_64_fixup_extent *fixups;
	xnu_boot_u64 writable_base = 0, chain_blob_pa = 0, chain_blob_bytes = 0;
	unsigned long reloc_bytes;
	unsigned long segment_bytes;
	unsigned long target_bytes;
	unsigned int i;
	int err;
	struct xnu_x86_boot_kc_local_reloc_audit result = { 0 };

	if (!args || !fileset || !outer_segments || !outer_segment_count ||
	    outer_segment_count > XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS ||
	    !source || !collection_size || !staged || !staged_image_size ||
	    !target_scratch || !target_capacity || !audit)
		return -EINVAL;
	segment_bytes = (unsigned long)outer_segment_count * sizeof(*outer_segments);
	target_bytes = (unsigned long)target_capacity * sizeof(*target_scratch);
	if (buffers_overlap(args, sizeof(*args), audit, sizeof(*audit)) ||
	    buffers_overlap(args, sizeof(*args), fileset, sizeof(*fileset)) ||
	    buffers_overlap(args, sizeof(*args), outer_segments, segment_bytes) ||
	    buffers_overlap(args, sizeof(*args), source, collection_size) ||
	    buffers_overlap(args, sizeof(*args), staged, staged_image_size) ||
	    buffers_overlap(fileset, sizeof(*fileset), outer_segments, segment_bytes) ||
	    buffers_overlap(fileset, sizeof(*fileset), source, collection_size) ||
	    buffers_overlap(fileset, sizeof(*fileset), staged, staged_image_size) ||
	    buffers_overlap(outer_segments, segment_bytes, source, collection_size) ||
	    buffers_overlap(outer_segments, segment_bytes, staged, staged_image_size) ||
	    buffers_overlap(target_scratch, target_bytes, args, sizeof(*args)) ||
	    buffers_overlap(target_scratch, target_bytes, fileset, sizeof(*fileset)) ||
	    buffers_overlap(target_scratch, target_bytes, outer_segments, segment_bytes) ||
	    buffers_overlap(target_scratch, target_bytes, source, collection_size) ||
	    buffers_overlap(target_scratch, target_bytes, staged, staged_image_size) ||
	    buffers_overlap(target_scratch, target_bytes, audit, sizeof(*audit)) ||
	    buffers_overlap(fileset, sizeof(*fileset), audit, sizeof(*audit)) ||
	    buffers_overlap(outer_segments, segment_bytes, audit, sizeof(*audit)) ||
	    buffers_overlap(source, collection_size, staged, staged_image_size) ||
	    buffers_overlap(source, collection_size, audit, sizeof(*audit)) ||
	    buffers_overlap(staged, staged_image_size, audit, sizeof(*audit)))
		return -EINVAL;
	err = xnu_x86_boot_args_validate(args);
	if (err)
		return err;
	if (staged_image_size != args->ksize)
		return -EINVAL;
	if (!(fileset->inspection_flags & XNU_MACHO_X86_64_IS_FILESET))
		return -EOPNOTSUPP;
	relocs = &fileset->fileset_local_relocs;
	fixups = &fileset->fileset_fixups;
	if (!relocs->command_present || !relocs->count)
		return -EOPNOTSUPP;
	if (target_capacity < relocs->count)
		return -ENOSPC;
	reloc_bytes = (unsigned long)relocs->count * 8UL;
	if (relocs->dataoff > collection_size ||
	    reloc_bytes > collection_size - relocs->dataoff ||
	    relocs->dataoff < relocs->linkedit_fileoff)
		return -ENOEXEC;
	{
		xnu_boot_u64 delta = relocs->dataoff - relocs->linkedit_fileoff;

		if (delta > relocs->linkedit_filesize ||
		    reloc_bytes > relocs->linkedit_filesize - delta ||
		    delta > relocs->linkedit_vmsize ||
		    reloc_bytes > relocs->linkedit_vmsize - delta)
			return -ENOEXEC;
	}
	if (fixups->datasize) {
		xnu_boot_u64 delta;

		if (fixups->dataoff < fixups->linkedit_fileoff)
			return -ENOEXEC;
		delta = fixups->dataoff - fixups->linkedit_fileoff;
		if (delta > fixups->linkedit_filesize ||
		    fixups->datasize > fixups->linkedit_filesize - delta ||
		    delta > fixups->linkedit_vmsize ||
		    fixups->datasize > fixups->linkedit_vmsize - delta ||
		    fixups->dataoff > collection_size ||
		    fixups->datasize > collection_size - fixups->dataoff ||
		    (xnu_boot_u64)fixups->linkedit_vmaddr + delta <
			fixups->linkedit_vmaddr)
			return -ENOEXEC;
		chain_blob_pa = (xnu_boot_u32)(fixups->linkedit_vmaddr + delta);
		if (chain_blob_pa > MAX_BOOT_PA - args->kslide)
			return -ERANGE;
		chain_blob_pa += args->kslide;
		chain_blob_bytes = fixups->datasize;
		if (chain_blob_pa > MAX_BOOT_PA ||
		    chain_blob_bytes > MAX_BOOT_PA + 1ULL - chain_blob_pa)
			return -ERANGE;
		result.table_disjoint_from_chain_metadata = 1;
		if (ranges_overlap_u64(relocs->dataoff, reloc_bytes,
				       fixups->dataoff, fixups->datasize))
			return -ENOEXEC;
	}
	for (i = 0; i < outer_segment_count; i++) {
		if (outer_segments[i].initprot & 2U) {
			if (((outer_segments[i].initprot | outer_segments[i].maxprot) & ~7U) ||
			    (outer_segments[i].initprot & ~outer_segments[i].maxprot) ||
			    !(outer_segments[i].maxprot & 2U))
				return -ENOEXEC;
			writable_base = (xnu_boot_u32)outer_segments[i].vmaddr;
			break;
		}
	}
	if (i == outer_segment_count)
		return -EOPNOTSUPP;
	if (writable_base > MAX_BOOT_PA - args->kslide)
		return -ERANGE;
	writable_base += args->kslide;
	if (writable_base > MAX_BOOT_PA || writable_base < args->kaddr ||
	    writable_base - args->kaddr >= staged_image_size)
		return -ERANGE;

	for (i = 0; i < relocs->count; i++) {
		const unsigned char *record = source + relocs->dataoff + (unsigned long)i * 8UL;
		xnu_boot_u32 raw_address = read_boot_u32le(record);
		xnu_boot_u32 bits = read_boot_u32le(record + 4U);
		xnu_boot_u32 length = (bits >> 25) & 3U;
		xnu_boot_u64 width, target_pa;
		unsigned int j, matches = 0;
		unsigned long source_offset = 0, staged_offset;

		if ((bits & 0x00ffffffU) || (bits & (1U << 24)) ||
		    (bits & (1U << 27)) || (bits >> 28))
			return -EOPNOTSUPP;
		if (length != 2U && length != 3U)
			return -EOPNOTSUPP;
		width = 1ULL << length;
		err = local_reloc_target_pa(writable_base, raw_address, &target_pa);
		if (err)
			return err;
		for (j = 0; j < outer_segment_count; j++) {
			const struct xnu_macho_x86_64_segment *segment = &outer_segments[j];
			xnu_boot_u64 segment_pa = (xnu_boot_u32)segment->vmaddr;
			xnu_boot_u64 delta;

			if (segment->filesize > segment->vmsize ||
			    segment->fileoff > collection_size ||
			    segment->filesize > collection_size - segment->fileoff ||
			    segment_pa > MAX_BOOT_PA - args->kslide)
				return -ENOEXEC;
			segment_pa += args->kslide;
			if (segment_pa > MAX_BOOT_PA ||
			    (segment->filesize &&
			     segment->filesize > MAX_BOOT_PA + 1ULL - segment_pa))
				return -ERANGE;
			if (target_pa < segment_pa)
				continue;
			delta = target_pa - segment_pa;
			if (delta > segment->filesize || width > segment->filesize - delta)
				continue;
			matches++;
			source_offset = (unsigned long)(segment->fileoff + delta);
		}
		if (matches != 1)
			return -ENOEXEC;
		if (target_pa > MAX_BOOT_PA ||
		    width > MAX_BOOT_PA + 1ULL - target_pa)
			return -ERANGE;
		if (target_pa < args->kaddr || target_pa - args->kaddr > staged_image_size ||
		    width > staged_image_size - (unsigned long)(target_pa - args->kaddr))
			return -ERANGE;
		staged_offset = (unsigned long)(target_pa - args->kaddr);
		if (chain_blob_bytes &&
		    ranges_overlap_u64(target_pa, width, chain_blob_pa, chain_blob_bytes))
			return -ENOEXEC;
		if (memcmp(staged + staged_offset, source + source_offset,
			   (unsigned long)width))
			return -EBADMSG;
		target_scratch[i].file_offset = source_offset;
		target_scratch[i].staged_offset = staged_offset;
		target_scratch[i].width = (xnu_boot_u32)width;
		if (width == 4U)
			result.width32_count++;
		else
			result.width64_count++;
		result.relocation_count++;
	}
	sort_local_reloc_targets(target_scratch, relocs->count);
	for (i = 1; i < relocs->count; i++) {
		const struct xnu_x86_boot_kc_local_reloc_target *previous =
			&target_scratch[i - 1U];

		if (target_scratch[i].file_offset < previous->file_offset + previous->width)
			return -ENOEXEC;
	}
	err = audit_outer_chain_targets(source, collection_size, fixups,
					outer_segments, outer_segment_count,
					target_scratch, relocs->count);
	if (err)
		return err;
	result.chained_target_disjointness_verified = 1;
	*audit = result;
	return 0;
}

int xnu_x86_boot_kc_apply_local_relocations(
	const struct xnu_x86_boot_args *args,
	struct xnu_macho_x86_64_info *fileset,
	struct xnu_macho_x86_64_segment *segment_scratch,
	unsigned int segment_capacity,
	const void *collection, unsigned long collection_size,
	void *staged_image, unsigned long staged_image_size,
	struct xnu_x86_boot_kc_local_reloc_target *target_scratch,
	unsigned int target_capacity,
	struct xnu_x86_boot_kc_local_reloc_audit *audit)
{
	struct xnu_macho_x86_64_segment *segments = segment_scratch;
	struct xnu_x86_boot_kc_local_reloc_audit result;
	unsigned char *staged = staged_image;
	unsigned long segment_bytes, target_bytes;
	unsigned int segment_count, i;
	int err;

	if (!args || !fileset || !segments || !segment_capacity ||
	    segment_capacity > XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS ||
	    !collection || !collection_size || !staged || !staged_image_size ||
	    !target_scratch || !target_capacity || !audit)
		return -EINVAL;
	segment_bytes = (unsigned long)segment_capacity * sizeof(*segments);
	target_bytes = (unsigned long)target_capacity * sizeof(*target_scratch);
	if (target_bytes / sizeof(*target_scratch) != target_capacity)
		return -EINVAL;
	/* inspect_outer_segments writes its output before verify_staged can
	 * perform its own alias checks, so reject every scratch/input collision
	 * here before allowing that first write. */
	if (buffers_overlap(segments, segment_bytes, args, sizeof(*args)) ||
	    buffers_overlap(segments, segment_bytes, fileset, sizeof(*fileset)) ||
	    buffers_overlap(segments, segment_bytes, collection, collection_size) ||
	    buffers_overlap(segments, segment_bytes, staged, staged_image_size) ||
	    buffers_overlap(segments, segment_bytes, target_scratch, target_bytes))
		return -EINVAL;
	if (buffers_overlap(fileset, sizeof(*fileset), args, sizeof(*args)) ||
	    buffers_overlap(fileset, sizeof(*fileset), collection, collection_size) ||
	    buffers_overlap(fileset, sizeof(*fileset), staged, staged_image_size) ||
	    buffers_overlap(fileset, sizeof(*fileset), target_scratch, target_bytes))
		return -EINVAL;
	if (buffers_overlap(audit, sizeof(*audit), args, sizeof(*args)) ||
	    buffers_overlap(audit, sizeof(*audit), fileset, sizeof(*fileset)) ||
	    buffers_overlap(audit, sizeof(*audit), segments, segment_bytes) ||
	    buffers_overlap(audit, sizeof(*audit), collection, collection_size) ||
	    buffers_overlap(audit, sizeof(*audit), staged, staged_image_size) ||
	    buffers_overlap(audit, sizeof(*audit), target_scratch, target_bytes))
		return -EINVAL;

	err = xnu_macho_x86_64_parse(collection, collection_size, fileset);
	if (err)
		return err;
	err = xnu_macho_x86_64_inspect_outer_segments(collection, collection_size,
							     segments, segment_capacity,
							     &segment_count);
	if (err)
		return err;
	err = xnu_x86_boot_kc_verify_staged(args, collection, collection_size,
						    staged, staged_image_size,
						    segments, segment_capacity);
	if (err)
		return err;
	err = xnu_x86_boot_kc_preflight_local_relocations(
		args, fileset, segments, segment_count, collection, collection_size,
		staged, staged_image_size, target_scratch, target_capacity, &result);
	if (err)
		return err;

	/* Validate all additions first: a malformed final record must not leave
	 * an earlier part of the staged image rebased. */
	for (i = 0; i < result.relocation_count; i++) {
		const struct xnu_x86_boot_kc_local_reloc_target *target =
			&target_scratch[i];
		xnu_boot_u64 value;

		if (target->staged_offset > staged_image_size ||
		    target->width > staged_image_size - target->staged_offset)
			return -ERANGE;
		if (target->width == 4U) {
			value = read_boot_u32le(staged + target->staged_offset);
			if (value > 0xffffffffULL - args->kslide)
				return -ERANGE;
		} else if (target->width == 8U) {
			value = read_boot_u64le(staged + target->staged_offset);
			if (value > (~(xnu_boot_u64)0) - args->kslide)
				return -ERANGE;
		} else {
			return -EOPNOTSUPP;
		}
	}

	for (i = 0; i < result.relocation_count; i++) {
		const struct xnu_x86_boot_kc_local_reloc_target *target =
			&target_scratch[i];
		unsigned char *location = staged + target->staged_offset;

		if (target->width == 4U) {
			xnu_boot_u32 value = read_boot_u32le(location);

			write_boot_u32le(location, value + (xnu_boot_u32)args->kslide);
		} else {
			xnu_boot_u64 value = read_boot_u64le(location);

			write_boot_u64le(location, value + args->kslide);
		}
	}
	*audit = result;
	return 0;
}

int xnu_x86_boot_kc_prepare(
	struct xnu_x86_boot_args *out,
	const struct xnu_x86_boot_args *base,
	xnu_boot_u64 header_pa, xnu_boot_u64 slide,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr)
{
	int err;

	if (!out || !base)
		return -EINVAL;
	/* Avoid corrupting the source even for partially overlapping objects. */
	if ((unsigned long)out <= (unsigned long)base ?
	    (unsigned long)base - (unsigned long)out < sizeof(*out) :
	    (unsigned long)out - (unsigned long)base < sizeof(*out))
		return -EINVAL;
	if (base->Revision != XNU_X86_BOOT_ARGS_REVISION || base->KC_hdrs_vaddr ||
	    base->arvRootHashStart || base->arvRootHashSize ||
	    base->arvManifestStart || base->arvManifestSize ||
	    base->bsARVRootHashStart || base->bsARVRootHashSize ||
	    base->bsARVManifestStart || base->bsARVManifestSize)
		return -EOPNOTSUPP;
	if (!header_pa || header_pa > MAX_BOOT_PA || slide > MAX_BOOT_PA)
		return -ERANGE;

	memcpy(out, base, sizeof(*out));
	out->Revision = BOOT_ARGS_KC_REVISION;
	out->KC_hdrs_vaddr = header_pa;
	out->kslide = (xnu_boot_u32)slide;
	err = xnu_x86_boot_kc_validate(out, layout, snapshot, fileset,
				       outer_text_vmaddr);
	if (err)
		memset(out, 0, sizeof(*out));
	return err;
}

int xnu_x86_boot_kc_validate_entry_span(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr,
	const struct xnu_macho_x86_64_segment *outer_segments,
	unsigned int outer_segment_count,
	xnu_boot_u64 collection_bytes, xnu_boot_u64 span_bytes)
{
	const struct xnu_macho_x86_64_segment *entry_segment = NULL;
	struct xnu_x86_expected_mapping mapping;
	xnu_boot_u64 rip, offset;
	unsigned int i;
	int err;

	if (!outer_segments || !outer_segment_count || !span_bytes ||
	    outer_segment_count > XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS)
		return -EINVAL;
	err = xnu_x86_boot_kc_validate(args, layout, snapshot, fileset,
					outer_text_vmaddr);
	if (err)
		return err;
	if (fileset->fileset_thread_state64_status != XNU_MACHO_X86_64_THREAD_STATE_VALID)
		return -EOPNOTSUPP;
	rip = fileset->fileset_thread_rip;
	if (span_bytes > ~(xnu_boot_u64)0 - rip)
		return span_bytes == 1 && rip == ~(xnu_boot_u64)0 ? -ENOEXEC : -ERANGE;
	for (i = 0; i < outer_segment_count; i++) {
		const struct xnu_macho_x86_64_segment *segment = &outer_segments[i];

		if (segment->vmsize > ~(xnu_boot_u64)0 - segment->vmaddr ||
		    segment->fileoff > collection_bytes ||
		    segment->filesize > collection_bytes - segment->fileoff)
			return -ENOEXEC;
		if (!segment->vmsize || rip >= segment->vmaddr + segment->vmsize ||
		    segment->vmaddr >= rip + span_bytes)
			continue;
		if (entry_segment)
			return -ENOEXEC;
		entry_segment = segment;
	}
	if (!entry_segment)
		return -ENOEXEC;
	if (rip < entry_segment->vmaddr)
		return -ENOEXEC;
	offset = rip - entry_segment->vmaddr;
	if (offset >= entry_segment->filesize || offset >= entry_segment->vmsize ||
	    span_bytes > entry_segment->filesize - offset ||
	    span_bytes > entry_segment->vmsize - offset ||
	    !(entry_segment->initprot & 4U) ||
	    ((entry_segment->initprot | entry_segment->maxprot) & ~7U) ||
	    (entry_segment->initprot & ~entry_segment->maxprot))
		return -ENOEXEC;
	err = expected_span(&mapping, args, rip, span_bytes, XNU_X86_PAGE_EXEC);
	if (err)
		return err;
	return xnu_x86_page_table_check_mapping(snapshot, layout->carveout_pa,
						layout->carveout_size, &mapping);
}

int xnu_x86_boot_kc_validate_entry(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr,
	const struct xnu_macho_x86_64_segment *outer_segments,
	unsigned int outer_segment_count,
	xnu_boot_u64 collection_bytes)
{
	return xnu_x86_boot_kc_validate_entry_span(args, layout, snapshot, fileset,
			outer_text_vmaddr, outer_segments, outer_segment_count,
			collection_bytes, 1);
}

int xnu_x86_boot_kc_validate_primary_target(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_segment *segments,
	unsigned int segment_count, xnu_boot_u64 collection_bytes,
	xnu_boot_u64 encoded_word, xnu_boot_u64 access_bytes,
	unsigned int permissions)
{
	const struct xnu_macho_x86_64_segment *target_segment = NULL;
	struct xnu_x86_expected_mapping mapping;
	xnu_boot_u64 base = ~(xnu_boot_u64)0, target, offset;
	unsigned int i;
	int err;

	if (!snapshot || !segments || !segment_count || !access_bytes ||
	    segment_count > XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS ||
	    (permissions & ~(XNU_X86_PAGE_WRITE | XNU_X86_PAGE_EXEC)))
		return -EINVAL;
	err = xnu_x86_boot_layout_validate(args, layout);
	if (err)
		return err;
	if (args->Revision != BOOT_ARGS_KC_REVISION || !args->KC_hdrs_vaddr ||
	    (encoded_word >> 63) || ((encoded_word >> 30) & 3U))
		return -EOPNOTSUPP;
	for (i = 0; i < segment_count; i++) {
		const struct xnu_macho_x86_64_segment *seg = &segments[i];

		if (seg->vmsize > ~(xnu_boot_u64)0 - seg->vmaddr ||
		    seg->fileoff > collection_bytes ||
		    seg->filesize > collection_bytes - seg->fileoff ||
		    seg->filesize > seg->vmsize)
			return -ENOEXEC;
		if (seg->vmaddr < base)
			base = seg->vmaddr;
	}
	/* Format 11 uses a 30-bit target from the lowest outer segment. */
	offset = encoded_word & ((1ULL << 30) - 1);
	if (offset > ~(xnu_boot_u64)0 - base)
		return -ERANGE;
	target = base + offset;
	if (access_bytes > ~(xnu_boot_u64)0 - target)
		return -ERANGE;
	for (i = 0; i < segment_count; i++) {
		const struct xnu_macho_x86_64_segment *seg = &segments[i];

		if (!seg->vmsize || target >= seg->vmaddr + seg->vmsize ||
		    seg->vmaddr >= target + access_bytes)
			continue;
		if (target_segment)
			return -ENOEXEC;
		target_segment = seg;
	}
	if (!target_segment || target < target_segment->vmaddr)
		return -ENOEXEC;
	offset = target - target_segment->vmaddr;
	if (offset >= target_segment->filesize || offset >= target_segment->vmsize ||
	    access_bytes > target_segment->filesize - offset ||
	    access_bytes > target_segment->vmsize - offset)
		return -ENOEXEC;
	err = expected_span(&mapping, args, target, access_bytes, permissions);
	if (err)
		return err;
	return xnu_x86_page_table_check_mapping(snapshot, layout->carveout_pa,
						layout->carveout_size, &mapping);
}

static xnu_boot_u16 kc_read16(const unsigned char *p)
{
	return (xnu_boot_u16)p[0] | ((xnu_boot_u16)p[1] << 8);
}

static xnu_boot_u32 kc_read32(const unsigned char *p)
{
	return (xnu_boot_u32)kc_read16(p) | ((xnu_boot_u32)kc_read16(p + 2) << 16);
}

static xnu_boot_u64 kc_read64(const unsigned char *p)
{
	return (xnu_boot_u64)kc_read32(p) | ((xnu_boot_u64)kc_read32(p + 4) << 32);
}

int xnu_x86_boot_kc_validate_primary_chains_count(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr,
	const struct xnu_macho_x86_64_segment *segments, unsigned int segment_count,
	const void *collection, unsigned long collection_bytes,
	xnu_boot_u64 *validated_words)
{
	const unsigned char *source = collection, *payload, *starts;
	const struct xnu_macho_x86_64_fixup_extent *fixups;
	xnu_boot_u64 words = 0, pages = 0, fixup_vm;
	xnu_boot_u32 starts_off, imports_off, symbols_off, starts_size, table_size;
	unsigned int i, j, records = 0;
	int err;

	if (!source || !segments || !segment_count ||
	    segment_count > XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS)
		return -EINVAL;
	err = xnu_x86_boot_kc_validate(args, layout, snapshot, fileset, outer_text_vmaddr);
	if (err)
		return err;
	fixups = &fileset->fileset_fixups;
	/* validate() already established that this full span is representable. */
	fixup_vm = fixups->linkedit_vmaddr +
		   (fixups->dataoff - fixups->linkedit_fileoff);
	if (fixups->dataoff > collection_bytes ||
	    fixups->datasize > collection_bytes - fixups->dataoff || fixups->datasize < 28)
		return -ENOEXEC;
	payload = source + fixups->dataoff;
	starts_off = kc_read32(payload + 4);
	imports_off = kc_read32(payload + 8);
	symbols_off = kc_read32(payload + 12);
	if (kc_read32(payload) || kc_read32(payload + 16) ||
	    kc_read32(payload + 20) > 3 || kc_read32(payload + 24))
		return -EOPNOTSUPP;
	if (starts_off < 28 || (starts_off & 3) ||
	    ((imports_off || symbols_off) &&
	     (imports_off < starts_off || symbols_off < imports_off ||
	      symbols_off > fixups->datasize)))
		return -ENOEXEC;
	starts_size = (imports_off ? imports_off : fixups->datasize);
	if (starts_off > starts_size || starts_size - starts_off < 4)
		return -ENOEXEC;
	starts_size -= starts_off;
	starts = payload + starts_off;
	table_size = 4U * (segment_count + 1U);
	if (kc_read32(starts) != segment_count || table_size > starts_size)
		return -ENOEXEC;

	for (i = 0; i < segment_count; i++) {
		const struct xnu_macho_x86_64_segment *seg = &segments[i];
		xnu_boot_u32 rec = kc_read32(starts + 4U * (i + 1U));
		xnu_boot_u32 rec_size;
		xnu_boot_u16 page_size, page_count;
		xnu_boot_u64 previous_end = 0;

		if (!rec)
			continue;
		if ((rec & 1) || rec < table_size || rec > starts_size || starts_size - rec < 22)
			return -ENOEXEC;
		rec_size = kc_read32(starts + rec);
		page_size = kc_read16(starts + rec + 4);
		page_count = kc_read16(starts + rec + 20);
		if ((rec_size & 1) || rec_size < 22U + 2U * page_count ||
		    rec_size > starts_size - rec)
			return -ENOEXEC;
		if (kc_read16(starts + rec + 6) != 11 ||
		    (page_size != 4096 && page_size != 16384))
			return -EOPNOTSUPP;
		if (kc_read64(starts + rec + 8) != seg->vmaddr - outer_text_vmaddr ||
		    !page_count || page_count > seg->vmsize / page_size + !!(seg->vmsize % page_size))
			return -ENOEXEC;
		for (j = 0; j < i; j++) {
			xnu_boot_u32 prior = kc_read32(starts + 4U * (j + 1U));

			if (prior && rec < prior + kc_read32(starts + prior) &&
			    prior < rec + rec_size)
				return -ENOEXEC;
		}
		if (pages > XNU_X86_BOOT_KC_MAX_CHAIN_PAGES - page_count)
			return -E2BIG;
		pages += page_count;
		records++;
		for (j = 0; j < page_count; j++) {
			xnu_boot_u16 start = kc_read16(starts + rec + 22U + 2U * j);
			xnu_boot_u64 page_base = (xnu_boot_u64)j * page_size;
			xnu_boot_u64 word_off, page_end = page_base + page_size;

			if (start == 0xffffU)
				continue;
			if (start & 0x8000U)
				return -EOPNOTSUPP;
			word_off = page_base + start;
			for (;;) {
				struct xnu_x86_expected_mapping mapping;
				xnu_boot_u64 word, step;

				if (word_off >= page_end || word_off < previous_end ||
				    seg->fileoff > collection_bytes || seg->filesize > collection_bytes - seg->fileoff ||
				    word_off > seg->filesize || seg->filesize - word_off < 8 ||
				    seg->vmsize > ~(xnu_boot_u64)0 - seg->vmaddr ||
				    word_off > seg->vmsize || seg->vmsize - word_off < 8)
					return -ENOEXEC;
				if (words == XNU_X86_BOOT_KC_MAX_CHAIN_WORDS)
					return -E2BIG;
				/* XNU reads this payload again while writing chain words. */
				if (seg->vmaddr + word_off < fixup_vm + fixups->datasize &&
				    fixup_vm < seg->vmaddr + word_off + 8)
					return -ENOEXEC;
				words++;
				word = kc_read64(source + (unsigned long)(seg->fileoff + word_off));
				err = expected_span(&mapping, args, seg->vmaddr + word_off, 8, XNU_X86_PAGE_WRITE);
				if (err)
					return err;
				err = xnu_x86_page_table_check_mapping(snapshot, layout->carveout_pa,
								       layout->carveout_size, &mapping);
				if (err)
					return err;
				err = xnu_x86_boot_kc_validate_primary_target(args, layout, snapshot,
									 segments, segment_count, collection_bytes,
									 word, 1, 0);
				if (err)
					return err;
				previous_end = word_off + 8;
				step = (word >> 51) & 0xfffU;
				if (!step)
					break;
				word_off += step;
			}
		}
	}
	if (!records || !words)
		return -ENOEXEC;
	if (validated_words)
		*validated_words = words;
	return 0;
}

int xnu_x86_boot_kc_validate_primary_chains(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr,
	const struct xnu_macho_x86_64_segment *segments, unsigned int segment_count,
	const void *collection, unsigned long collection_bytes)
{
	return xnu_x86_boot_kc_validate_primary_chains_count(args, layout, snapshot,
		fileset, outer_text_vmaddr, segments, segment_count, collection,
		collection_bytes, NULL);
}

// SPDX-License-Identifier: GPL-2.0-only
/* Development checks for a pre-rebase BootKC staging image. */
#define _POSIX_C_SOURCE 200809L
#include "../../../xnu-ko/x86_64_boot_kc.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>

struct mapped_file {
	int fd;
	void *data;
	unsigned long size;
	struct stat stat;
};

struct relocation_sample {
	uint64_t file_offset;
	uint64_t staged_offset;
	uint64_t original;
	uint64_t expected;
	unsigned int width;
	int valid;
};

static uint32_t sample_read_u32le(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t sample_read_u64le(const unsigned char *p)
{
	return (uint64_t)sample_read_u32le(p) |
	       ((uint64_t)sample_read_u32le(p + 4) << 32);
}

static void sample_write_u32le(unsigned char *p, uint32_t value)
{
	p[0] = (unsigned char)value;
	p[1] = (unsigned char)(value >> 8);
	p[2] = (unsigned char)(value >> 16);
	p[3] = (unsigned char)(value >> 24);
}

static void sample_write_u64le(unsigned char *p, uint64_t value)
{
	sample_write_u32le(p, (uint32_t)value);
	sample_write_u32le(p + 4, (uint32_t)(value >> 32));
}

static int sample_local_reloc_target_pa(uint64_t writable_base,
					uint32_t raw_address,
					uint64_t *target_pa)
{
	uint64_t magnitude;

	if (!target_pa)
		return -EINVAL;
	if (raw_address & 0x80000000U) {
		magnitude = (uint64_t)(~raw_address) + 1ULL;
		if (writable_base < magnitude)
			return -ERANGE;
		*target_pa = writable_base - magnitude;
	} else {
		if (writable_base > UINT32_MAX - (uint64_t)raw_address)
			return -ERANGE;
		*target_pa = writable_base + raw_address;
	}
	return 0;
}

static int test_sample_local_reloc_target_pa(void)
{
	uint64_t target;
	int err;

	err = sample_local_reloc_target_pa(0x10000000ULL, 0x00001234U,
					   &target);
	if (err || target != 0x10001234ULL)
		return -EIO;
	err = sample_local_reloc_target_pa(0x10000000ULL, 0xfffffff0U,
					   &target);
	if (err || target != 0x0ffffff0ULL)
		return -EIO;
	err = sample_local_reloc_target_pa(0x90000000ULL, 0x80000000U,
					   &target);
	if (err || target != 0x10000000ULL)
		return -EIO;
	if (sample_local_reloc_target_pa(0xfffffff0ULL, 0x20U, &target) != -ERANGE)
		return -EIO;
	if (sample_local_reloc_target_pa(0x10ULL, 0xffffffe0U, &target) != -ERANGE)
		return -EIO;
	return 0;
}

static int capture_relocation_sample(unsigned int width,
				     uint64_t file_offset, uint64_t staged_offset,
				     const struct mapped_file *source,
				     const struct mapped_file *image,
				     uint64_t slide,
				     struct relocation_sample *sample)
{
	const unsigned char *source_bytes, *image_bytes;
	uint64_t original, staged;

	if (!source || !image || !sample ||
	    (width != 4U && width != 8U) || !slide ||
	    file_offset > source->size || width > source->size - file_offset ||
	    staged_offset > image->size || width > image->size - staged_offset)
		return -ERANGE;
	source_bytes = source->data;
	image_bytes = image->data;
	if (width == 4U) {
		original = sample_read_u32le(source_bytes + file_offset);
		staged = sample_read_u32le(image_bytes + staged_offset);
		if (slide > UINT32_MAX || original > UINT32_MAX - slide)
			return -ERANGE;
	} else {
		original = sample_read_u64le(source_bytes + file_offset);
		staged = sample_read_u64le(image_bytes + staged_offset);
		if (original > UINT64_MAX - slide)
			return -ERANGE;
	}
	if (original != staged)
		return -EIO;
	sample->file_offset = file_offset;
	sample->staged_offset = staged_offset;
	sample->original = original;
	sample->expected = original + slide;
	sample->width = width;
	sample->valid = 1;
	return 0;
}

static int preflight_target_matches(
	const struct xnu_x86_boot_kc_local_reloc_target *targets,
	unsigned int target_count, const struct relocation_sample *sample)
{
	unsigned int i, matches = 0;

	for (i = 0; i < target_count; i++) {
		if (targets[i].file_offset == sample->file_offset &&
		    targets[i].staged_offset == sample->staged_offset &&
		    targets[i].width == sample->width)
			matches++;
	}
	return matches == 1U ? 0 : -EIO;
}

/* Independently decode the real table records and map their signed target
 * addresses through the outer segments. This checks the preflight's selected
 * sample offsets before using the immutable source bytes as the value oracle.
 */
static int capture_relocation_samples(
	const struct xnu_macho_x86_64_info *fileset,
	const struct xnu_macho_x86_64_segment *segments,
	unsigned int segment_count,
	const struct xnu_x86_boot_kc_local_reloc_target *targets,
	unsigned int target_count,
	const struct mapped_file *source, const struct mapped_file *image,
	uint64_t image_pa, uint64_t slide,
	struct relocation_sample *sample32, struct relocation_sample *sample64)
{
	const struct xnu_macho_x86_64_local_reloc_extent *relocs;
	const unsigned char *source_bytes;
	uint64_t writable_base = 0;
	unsigned int i;
	int err;

	if (!fileset || !segments || !segment_count ||
	    (targets && !target_count) || (!targets && target_count) ||
	    !source || !image || !sample32 || !sample64 || !slide ||
	    slide > UINT32_MAX)
		return -EINVAL;
	source_bytes = source->data;
	relocs = &fileset->fileset_local_relocs;
	if (!relocs->command_present || !relocs->count ||
	    relocs->dataoff > source->size ||
	    relocs->count > (source->size - relocs->dataoff) / 8U)
		return -ERANGE;
	for (i = 0; i < segment_count; i++) {
		if (segments[i].initprot & 2U) {
			writable_base = (uint32_t)segments[i].vmaddr;
			break;
		}
	}
	if (i == segment_count || writable_base > UINT32_MAX - slide)
		return -ERANGE;
	writable_base += slide;

	for (i = 0; i < relocs->count; i++) {
		const unsigned char *record = source_bytes + relocs->dataoff + (unsigned long)i * 8UL;
		uint32_t raw_address = sample_read_u32le(record);
		uint32_t bits = sample_read_u32le(record + 4U);
		uint32_t length = (bits >> 25) & 3U;
		unsigned int width, j, matches = 0;
		uint64_t target_pa, file_offset = 0, staged_offset;
		struct relocation_sample *sample;

		if (sample32->valid && sample64->valid)
			break;
		if ((bits & 0x00ffffffU) || (bits & (1U << 24)) ||
		    (bits & (1U << 27)) || (bits >> 28) ||
		    (length != 2U && length != 3U))
			return -EOPNOTSUPP;
		width = 1U << length;
		sample = width == 4U ? sample32 : sample64;
		if (sample->valid)
			continue;
		err = sample_local_reloc_target_pa(writable_base, raw_address,
						   &target_pa);
		if (err)
			return err;
		for (j = 0; j < segment_count; j++) {
			const struct xnu_macho_x86_64_segment *segment = &segments[j];
			uint64_t segment_pa = (uint32_t)segment->vmaddr;
			uint64_t delta;

			if (segment->filesize > segment->vmsize ||
			    segment->fileoff > source->size ||
			    segment->filesize > source->size - segment->fileoff ||
			    segment_pa > UINT32_MAX - slide)
				return -ENOEXEC;
			segment_pa += slide;
			if (target_pa < segment_pa)
				continue;
			delta = target_pa - segment_pa;
			if (delta > segment->filesize ||
			    width > segment->filesize - delta)
				continue;
			matches++;
			file_offset = segment->fileoff + delta;
		}
		if (matches != 1U || target_pa < image_pa ||
		    target_pa - image_pa > image->size ||
		    width > image->size - (target_pa - image_pa))
			return -ENOEXEC;
		staged_offset = target_pa - image_pa;
		err = capture_relocation_sample(width, file_offset, staged_offset,
						 source, image, slide, sample);
		if (!err && targets)
			err = preflight_target_matches(targets, target_count, sample);
		if (err)
			return err;
	}
	return sample32->valid && sample64->valid ? 0 : -EOPNOTSUPP;
}

static int check_relocation_sample(const struct relocation_sample *sample,
				   const struct mapped_file *image)
{
	const unsigned char *bytes = image->data;
	uint64_t actual;

	if (!sample || !sample->valid ||
	    sample->staged_offset > image->size ||
	    sample->width > image->size - sample->staged_offset)
		return -EINVAL;
	if (sample->width == 4U)
		actual = sample_read_u32le(bytes + sample->staged_offset);
	else if (sample->width == 8U)
		actual = sample_read_u64le(bytes + sample->staged_offset);
	else
		return -EOPNOTSUPP;
	return actual == sample->expected && actual != sample->original ? 0 : -EIO;
}

static int test_sample_relocation_destinations(void)
{
	unsigned char source_bytes[128] = { 0 };
	unsigned char image_bytes[0x3000] = { 0 };
	struct mapped_file source = { .data = source_bytes, .size = sizeof(source_bytes) };
	struct mapped_file image = { .data = image_bytes, .size = sizeof(image_bytes) };
	struct xnu_macho_x86_64_info fileset = { 0 };
	struct xnu_macho_x86_64_segment segments[3] = {
		{ .vmaddr = 0x2000, .vmsize = 16, .fileoff = 0, .filesize = 16,
		  .initprot = 2 },
		{ .vmaddr = 0x1000, .vmsize = 16, .fileoff = 32, .filesize = 16,
		  .initprot = 7 },
		{ .vmaddr = 0x3000, .vmsize = 16, .fileoff = 96, .filesize = 16,
		  .initprot = 7 },
	};
	struct relocation_sample sample32 = { 0 }, sample64 = { 0 };
	const uint32_t original32 = 0x1000U;
	const uint64_t original64 = 0x100000000ULL;
	const uint32_t expected32 = 0x5000U;
	const uint64_t expected64 = 0x100004000ULL;
	int err;

	fileset.fileset_local_relocs.command_present = 1;
	fileset.fileset_local_relocs.dataoff = 112;
	fileset.fileset_local_relocs.count = 2;
	sample_write_u32le(source_bytes + 112, 0xfffff004U);
	sample_write_u32le(source_bytes + 116, 2U << 25);
	sample_write_u32le(source_bytes + 120, 0x00001008U);
	sample_write_u32le(source_bytes + 124, 3U << 25);
	sample_write_u32le(source_bytes + 36, original32);
	sample_write_u64le(source_bytes + 104, original64);
	sample_write_u32le(image_bytes + 4, original32);
	sample_write_u64le(image_bytes + 0x2008, original64);

	err = capture_relocation_samples(&fileset, segments, 3, NULL, 0,
					 &source, &image, 0x5000, 0x4000,
					 &sample32, &sample64);
	if (err || sample32.expected != expected32 ||
	    sample64.expected != expected64 ||
	    sample32.file_offset != 36 || sample32.staged_offset != 4 ||
	    sample32.width != 4U || sample64.file_offset != 104 ||
	    sample64.staged_offset != 0x2008 || sample64.width != 8U)
		return -EIO;
	if (check_relocation_sample(&sample32, &image) != -EIO ||
	    check_relocation_sample(&sample64, &image) != -EIO)
		return -EIO;
	sample_write_u32le(image_bytes + sample32.staged_offset, expected32);
	sample_write_u64le(image_bytes + sample64.staged_offset, expected64);
	if (check_relocation_sample(&sample32, &image) ||
	    check_relocation_sample(&sample64, &image))
		return -EIO;
	return 0;
}

static int map_file(const char *path, int writable, struct mapped_file *file)
{
	file->fd = open(path, O_RDONLY | O_NONBLOCK);
	if (file->fd < 0)
		return -1;
	if (fstat(file->fd, &file->stat) || !S_ISREG(file->stat.st_mode) ||
	    file->stat.st_size <= 0 || (uint64_t)file->stat.st_size > ULONG_MAX) {
		close(file->fd);
		return -1;
	}
	file->size = (unsigned long)file->stat.st_size;
	file->data = mmap(NULL, file->size, PROT_READ | (writable ? PROT_WRITE : 0),
			  MAP_PRIVATE, file->fd, 0);
	if (file->data == MAP_FAILED) {
		close(file->fd);
		return -1;
	}
	return 0;
}

static void unmap_file(struct mapped_file *file)
{
	munmap(file->data, file->size);
	close(file->fd);
}

static int parse_u64(const char *s, uint64_t *result)
{
	char *end;
	unsigned long long n;

	if (!*s || *s == '-')
		return -1;
	errno = 0;
	n = strtoull(s, &end, 0);
	if (errno || *end)
		return -1;
	*result = n;
	return 0;
}

int main(int argc, char **argv)
{
	struct xnu_x86_boot_args args = { 0 };
	struct xnu_macho_x86_64_info fileset;
	struct xnu_macho_x86_64_segment *scratch;
	struct xnu_x86_boot_kc_local_reloc_target *target_scratch = NULL;
	struct xnu_x86_boot_kc_local_reloc_audit relocation_audit;
	struct xnu_x86_boot_kc_local_reloc_audit preflight_audit;
	struct relocation_sample sample32 = { 0 }, sample64 = { 0 };
	struct mapped_file source, image;
	uint64_t header, slide, base, size;
	unsigned int relocation_count = 0, outer_segment_count = 0;
	int file_argument = 1;
	int apply_relocations = 0, check_zero_gaps = 0;
	int err;

	if (argc == 2 && !strcmp(argv[1], "--self-test-local-reloc-map")) {
		err = test_sample_local_reloc_target_pa();
		if (!err)
			err = test_sample_relocation_destinations();
		if (err) {
			fprintf(stderr, "local-relocation destination fixtures failed: %d\n", err);
			return 1;
		}
		puts("BOOTKC_LOCAL_RELOCATION_MAP_FIXTURES destination_pairs=pass positive=pass negative=pass overflow=pass no_op=detected");
		return 0;
	}
	if (argc == 8) {
		apply_relocations = !strcmp(argv[1], "--apply-local-relocations");
		check_zero_gaps = !strcmp(argv[1], "--verify-zero-gaps");
		if (apply_relocations || check_zero_gaps)
			file_argument = 2;
	}
	if (argc != file_argument + 6 ||
	    parse_u64(argv[file_argument + 2], &header) ||
	    parse_u64(argv[file_argument + 3], &slide) ||
	    parse_u64(argv[file_argument + 4], &base) ||
	    parse_u64(argv[file_argument + 5], &size) ||
	    slide > UINT32_MAX || base > UINT32_MAX || size > UINT32_MAX) {
		fprintf(stderr, "usage: %s [--verify-zero-gaps | --apply-local-relocations] BOOTKC IMAGE HEADER_PA SLIDE IMAGE_PA IMAGE_BYTES\n",
			argv[0]);
		return 2;
	}
	if (map_file(argv[file_argument], 0, &source)) {
		fprintf(stderr, "could not map source collection\n");
		return 1;
	}
	if (map_file(argv[file_argument + 1], apply_relocations, &image)) {
		fprintf(stderr, "could not map staged image\n");
		unmap_file(&source);
		return 1;
	}
	if (source.stat.st_dev == image.stat.st_dev && source.stat.st_ino == image.stat.st_ino) {
		fprintf(stderr, "source and image must be separate files\n");
		err = -EINVAL;
		goto out;
	}
	scratch = calloc(XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS, sizeof(*scratch));
	if (!scratch) {
		err = -ENOMEM;
		goto out;
	}
	/* These placeholder core fields satisfy offline staged-image validation;
	 * they are not an EFI handoff or runtime boot metadata. */
	args.Version = XNU_X86_BOOT_ARGS_VERSION;
	args.Revision = 1;
	args.efiMode = XNU_X86_BOOT_ARGS_EFI_MODE_64;
	args.MemoryMap = 0x1000;
	args.MemoryMapSize = sizeof(struct xnu_x86_efi_memory_range);
	args.MemoryMapDescriptorSize = sizeof(struct xnu_x86_efi_memory_range);
	args.deviceTreeP = 0x2000;
	args.deviceTreeLength = 4;
	args.kaddr = (xnu_boot_u32)base;
	args.ksize = (xnu_boot_u32)size;
	args.kslide = (xnu_boot_u32)slide;
	args.KC_hdrs_vaddr = header;
	if (check_zero_gaps) {
		err = xnu_x86_boot_kc_verify_staged_image(
			&args, source.data, source.size, image.data, image.size,
			scratch, XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS);
	} else if (!apply_relocations) {
		err = xnu_x86_boot_kc_verify_staged(
			&args, source.data, source.size, image.data, image.size,
			scratch, XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS);
	} else {
		err = xnu_macho_x86_64_parse(source.data, source.size, &fileset);
		if (!err && (!fileset.fileset_local_relocs.command_present ||
			     !fileset.fileset_local_relocs.count))
			err = -EOPNOTSUPP;
		if (!err) {
			relocation_count = fileset.fileset_local_relocs.count;
			target_scratch = calloc(relocation_count, sizeof(*target_scratch));
			if (!target_scratch)
				err = -ENOMEM;
		}
		if (!err)
			err = xnu_macho_x86_64_inspect_outer_segments(
					 source.data, source.size, scratch,
					 XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS,
					 &outer_segment_count);
		if (!err)
			err = xnu_x86_boot_kc_verify_staged(
					 &args, source.data, source.size, image.data, image.size,
					 scratch, XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS);
		if (!err)
			err = xnu_x86_boot_kc_preflight_local_relocations(
					 &args, &fileset, scratch, outer_segment_count,
					 source.data, source.size, image.data, image.size,
					 target_scratch, relocation_count, &preflight_audit);
		if (!err && (preflight_audit.relocation_count != relocation_count ||
			     preflight_audit.width32_count == 0 ||
			     preflight_audit.width64_count == 0))
			err = -EIO;
		if (!err)
			err = capture_relocation_samples(
					 &fileset, scratch, outer_segment_count,
					 target_scratch, relocation_count, &source, &image,
					 base, slide, &sample32, &sample64);
		if (!err)
			err = xnu_x86_boot_kc_apply_local_relocations(
				&args, &fileset, scratch, XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS,
				source.data, source.size, image.data, image.size,
				target_scratch, relocation_count, &relocation_audit);
		if (!err && (relocation_audit.relocation_count != relocation_count ||
			     relocation_audit.width32_count != preflight_audit.width32_count ||
			     relocation_audit.width64_count != preflight_audit.width64_count))
			err = -EIO;
		if (!err)
			err = check_relocation_sample(&sample32, &image);
		if (!err)
			err = check_relocation_sample(&sample64, &image);
	}
	free(target_scratch);
	free(scratch);
out:
	unmap_file(&image);
	unmap_file(&source);
	if (err) {
		fprintf(stderr, "BootKC staged %s failed: %d\n",
			apply_relocations ? "local relocation check" : "identity", err);
		return 1;
	}
	puts("BOOTKC_STAGED_SEGMENTS_MATCH_PRE_REBASE");
	if (check_zero_gaps)
		puts("BOOTKC_STAGED_GAPS_ZERO");
	if (apply_relocations)
		printf("BOOTKC_LOCAL_RELOCATIONS_APPLIED_PRIVATE count=%u width32=%u width64=%u chain_disjoint=%u\n",
		       relocation_audit.relocation_count, relocation_audit.width32_count,
		       relocation_audit.width64_count,
		       relocation_audit.chained_target_disjointness_verified);
	if (apply_relocations)
		puts("BOOTKC_LOCAL_RELOCATION_SAMPLE_CHECK target_mapping=pass width32=pass width64=pass");
	return 0;
}

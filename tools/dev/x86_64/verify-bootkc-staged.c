// SPDX-License-Identifier: GPL-2.0-only
/* Read-only development check for a pre-rebase BootKC staging image. */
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

static int map_file(const char *path, struct mapped_file *file)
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
	file->data = mmap(NULL, file->size, PROT_READ, MAP_PRIVATE, file->fd, 0);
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
	const char *program = argv[0];
	struct xnu_x86_boot_args args = { 0 };
	struct xnu_macho_x86_64_segment *scratch;
	struct mapped_file source, image;
	uint64_t header, slide, base, size;
	int check_zero_gaps = argc > 1 && !strcmp(argv[1], "--verify-zero-gaps");
	int err;

	if (check_zero_gaps) {
		argc--;
		argv++;
	}
	if (argc != 7 || parse_u64(argv[3], &header) || parse_u64(argv[4], &slide) ||
	    parse_u64(argv[5], &base) || parse_u64(argv[6], &size) ||
	    slide > UINT32_MAX || base > UINT32_MAX || size > UINT32_MAX) {
		fprintf(stderr, "usage: %s [--verify-zero-gaps] BOOTKC IMAGE HEADER_PA SLIDE IMAGE_PA IMAGE_BYTES\n",
			program);
		return 2;
	}
	if (map_file(argv[1], &source)) {
		fprintf(stderr, "could not map source collection\n");
		return 1;
	}
	if (map_file(argv[2], &image)) {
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
	/* These placeholder core fields allow the identity-only check; they are
	 * not an EFI handoff, and do not validate runtime boot metadata. */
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
	if (check_zero_gaps)
		err = xnu_x86_boot_kc_verify_staged_image(&args, source.data, source.size,
							 image.data, image.size, scratch,
							 XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS);
	else
		err = xnu_x86_boot_kc_verify_staged(&args, source.data, source.size,
						    image.data, image.size, scratch,
						    XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS);
	free(scratch);
out:
	unmap_file(&image);
	unmap_file(&source);
	if (err) {
		fprintf(stderr, "BootKC staged identity failed: %d\n", err);
		return 1;
	}
	puts("BOOTKC_STAGED_SEGMENTS_MATCH_PRE_REBASE");
	if (check_zero_gaps)
		puts("BOOTKC_STAGED_GAPS_ZERO");
	return 0;
}

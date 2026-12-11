// SPDX-License-Identifier: GPL-2.0-only
/* Offline test: check source chains using a synthetic, uninstalled BootPTD. */
#define _POSIX_C_SOURCE 200809L
#include "../../xnu-ko/x86_64_boot_kc.h"
#include "../../xnu-ko/x86_64_boot_ptd.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>

#define OWNED_PA 0x02000000ULL
#define OWNED_BYTES 0x05000000ULL
#define TABLE_PA (OWNED_PA + 0x10000ULL)
#define PAGE_BYTES 4096ULL
#define PAGE_ENTRIES 512U

static int parse_number(const char *s, uint64_t *out)
{
	char *end;
	unsigned long long n;

	if (!*s || *s == '-')
		return -1;
	errno = 0;
	n = strtoull(s, &end, 0);
	if (errno || *end)
		return -1;
	*out = n;
	return 0;
}

int main(int argc, char **argv)
{
	struct xnu_x86_boot_args args, candidate;
	struct xnu_x86_boot_args_core core = {
		.command_line = "",
		.memory_map_pa = OWNED_PA + PAGE_BYTES,
		.memory_map_size = sizeof(struct xnu_x86_efi_memory_range),
		.memory_map_descriptor_size = sizeof(struct xnu_x86_efi_memory_range),
		.memory_map_descriptor_version = 1,
		.device_tree_pa = OWNED_PA + 2 * PAGE_BYTES,
		.device_tree_size = 48,
		.boot_mem_start = OWNED_PA,
		.boot_mem_size = OWNED_BYTES,
		.physical_memory_size = OWNED_BYTES,
	};
	struct xnu_x86_boot_layout layout = {
		.carveout_pa = OWNED_PA, .carveout_size = OWNED_BYTES,
		.boot_args_pa = OWNED_PA, .bootstrap_bytes = 0x210000,
		.idle_kernel_pt_pages = 500,
	};
	struct xnu_x86_page_table_snapshot snapshot = {
		.pa = TABLE_PA, .root_pa = TABLE_PA, .physical_bits = 46,
	};
	struct xnu_macho_x86_64_info *fileset = NULL;
	struct xnu_macho_x86_64_segment *segments = NULL;
	xnu_boot_u64 *tables = NULL, text_vm = 0, validated_words = 0;
	uint64_t header, slide, base, size;
	unsigned int count = 0, i, text_count = 0, hib_count = 0;
	struct stat st;
	void *source = MAP_FAILED;
	int fd = -1, err = -1;

	if (argc != 6 || parse_number(argv[2], &header) || parse_number(argv[3], &slide) ||
	    parse_number(argv[4], &base) || parse_number(argv[5], &size) ||
	    header > UINT32_MAX || slide > UINT32_MAX || base > UINT32_MAX || size > UINT32_MAX) {
		fprintf(stderr, "usage: %s BOOTKC HEADER_PA SLIDE IMAGE_PA IMAGE_BYTES\n", argv[0]);
		return 2;
	}
	fd = open(argv[1], O_RDONLY);
	if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0)
		goto out;
	source = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (source == MAP_FAILED)
		goto out;
	fileset = calloc(1, sizeof(*fileset));
	segments = calloc(XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS, sizeof(*segments));
	tables = calloc(6 * PAGE_ENTRIES, sizeof(*tables));
	if (!fileset || !segments || !tables)
		goto out;
	err = xnu_macho_x86_64_parse(source, (unsigned long)st.st_size, fileset);
	if (err)
		goto out;
	err = xnu_macho_x86_64_inspect_outer_segments(source, (unsigned long)st.st_size,
							segments, XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS, &count);
	if (err)
		goto out;
	for (i = 0; i < count; i++) {
		static const unsigned char text[16] = "__TEXT", hib[16] = "__HIB";

		if (!memcmp(segments[i].name, text, sizeof(text))) {
			text_vm = segments[i].vmaddr;
			text_count++;
		}
		if (!memcmp(segments[i].name, hib, sizeof(hib))) {
			layout.hib_bytes = segments[i].vmsize;
			hib_count++;
		}
	}
	if (text_count != 1 || hib_count != 1) {
		err = -EINVAL;
		goto out;
	}
	core.kernel_pa = base;
	core.kernel_size = size;
	err = xnu_x86_boot_args_build_core(&args, &core);
	if (err)
		goto out;
	tables[0] = (TABLE_PA + PAGE_BYTES) | 3;
	tables[511] = tables[0];
	for (i = 0; i < 4; i++)
		tables[PAGE_ENTRIES + i] = (TABLE_PA + (2 + i) * PAGE_BYTES) | 3;
	err = xnu_x86_boot_ptd_build(tables + 2 * PAGE_ENTRIES, XNU_X86_BOOT_PTD_ENTRIES,
				     OWNED_PA, OWNED_BYTES);
	if (err)
		goto out;
	snapshot.entries = tables;
	snapshot.size = 6 * PAGE_BYTES;
	err = xnu_x86_page_table_audit(&snapshot, OWNED_PA, OWNED_BYTES);
	if (err)
		goto out;
	err = xnu_x86_boot_kc_prepare(&candidate, &args, header, slide, &layout,
				       &snapshot, fileset, text_vm);
	if (err)
		goto out;
	err = xnu_x86_boot_kc_validate_primary_chains_count(&candidate, &layout, &snapshot, fileset,
						      text_vm, segments, count, source, (unsigned long)st.st_size,
						      &validated_words);
out:
	free(tables);
	free(segments);
	free(fileset);
	if (source != MAP_FAILED)
		munmap(source, (size_t)st.st_size);
	if (fd >= 0)
		close(fd);
	if (err) {
		fprintf(stderr, "BootKC chain preflight failed: %d\n", err);
		return 1;
	}
	printf("BOOTKC_PRIMARY_CHAINS_VALIDATED_SYNTHETIC_ROOT=%llu\n",
	       (unsigned long long)validated_words);
	return 0;
}

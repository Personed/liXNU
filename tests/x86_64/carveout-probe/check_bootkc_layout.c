// SPDX-License-Identifier: APSL-2.0
#include "x86_64_boot_layout.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Placement dimensions from the 25G342 OTA BootKC in #278. */
#define IMAGE_BYTES 0x4078000U
#define HIB_BYTES 0x100000U
#define BOOTSTRAP_BYTES 0x203000U
#define NKPT 500U
#define SMALL_BYTES 0x200000U
#define FULL_BYTES 0x8000000U
#define MAX_BASE 0x3a400000U

static unsigned long parse_value(const char *text)
{
	char *end;
	unsigned long value;

	errno = 0;
	value = strtoul(text, &end, 0);
	if (errno || end == text || *end) {
		fprintf(stderr, "bad layout input: %s\n", text);
		exit(2);
	}
	return value;
}

static int check_layout(unsigned long base, unsigned long bytes, int expected)
{
	const struct xnu_x86_boot_args args = {
		.Version = 2, .Revision = 1, .efiMode = 64,
		.kaddr = base + 0x100000, .ksize = IMAGE_BYTES, .kslide = base,
		.KC_hdrs_vaddr = base + 0x200000,
		.MemoryMap = base + 0x1000,
		.MemoryMapSize = sizeof(struct xnu_x86_efi_memory_range),
		.MemoryMapDescriptorSize = sizeof(struct xnu_x86_efi_memory_range),
		.deviceTreeP = base + 0x2000, .deviceTreeLength = 48,
		.bootMemStart = base, .bootMemSize = bytes,
		.PhysicalMemorySize = bytes,
	};
	const struct xnu_x86_boot_layout layout = {
		.carveout_pa = base, .carveout_size = bytes, .boot_args_pa = base,
		.bootstrap_bytes = BOOTSTRAP_BYTES, .hib_bytes = HIB_BYTES,
		.idle_kernel_pt_pages = NKPT,
	};
	int result = xnu_x86_boot_layout_validate(&args, &layout);

	printf("LIXNU_CARVEOUT layout base=%#lx bytes=%lu result=%d expected=%d\n",
	       base, bytes, result, expected);
	return result != expected;
}

int main(int argc, char **argv)
{
	unsigned long base, bytes;

	if (argc == 2 && !strcmp(argv[1], "--boundary")) {
		int at_limit = check_layout(MAX_BASE, FULL_BYTES, 0);
		int above_limit = check_layout(MAX_BASE + SMALL_BYTES, FULL_BYTES, -ERANGE);

		return at_limit || above_limit;
	}
	if (argc != 3) {
		fprintf(stderr, "usage: %s PHYSICAL_BASE ALLOCATED_BYTES | --boundary\n", argv[0]);
		return 2;
	}
	base = parse_value(argv[1]);
	bytes = parse_value(argv[2]);
	if (!base || base % SMALL_BYTES || base > MAX_BASE ||
	    (bytes != SMALL_BYTES && bytes != FULL_BYTES)) {
		fprintf(stderr, "unexpected carveout base=%#lx bytes=%lu\n", base, bytes);
		return 1;
	}
	return check_layout(base, bytes, bytes == FULL_BYTES ? 0 : -ERANGE);
}

// SPDX-License-Identifier: GPL-2.0-only
/* Exercise Linux-owned physical pages in a disposable x86_64 VM. */
#include <linux/gfp.h>
#include <linux/firmware.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/topology.h>
#include <linux/sizes.h>
#include <asm/io.h>
#include "bootkc_manifest.h"
#include "x86_64_boot_layout.h"


static unsigned long bytes = SZ_2M;
module_param(bytes, ulong, 0400);
static unsigned long max_base = 0x3a400000;
module_param(max_base, ulong, 0400);
static bool stage_bootkc;
module_param(stage_bootkc, bool, 0400);
static bool stage_manifest;
module_param(stage_manifest, bool, 0400);
static char *manifest_sha256;
module_param(manifest_sha256, charp, 0400);

static u8 *memory;
static phys_addr_t base;
static bool image_written;

static void release_owned_pages(void)
{
	if (image_written) {
		memzero_explicit(memory + BOOTKC_IMAGE_OFFSET, BOOTKC_IMAGE_BYTES);
		image_written = false;
	}
#ifdef HAVE_CONTIG_PAGES
	if (bytes == SZ_128M)
		free_contig_range(PHYS_PFN(base), bytes >> PAGE_SHIFT);
	else
#endif
		free_pages_exact(memory, bytes);
	memory = NULL;
	pr_info("LIXNU_CARVEOUT released base=%#llx bytes=%lu\n",
		(unsigned long long)base, bytes);
}

static int stage_bootkc_image(void)
{
	struct xnu_x86_boot_args *args;
	const struct xnu_x86_boot_layout layout = {
		.carveout_pa = base, .carveout_size = bytes, .boot_args_pa = base,
		.bootstrap_bytes = 0x203000, .hib_bytes = SZ_1M,
		.idle_kernel_pt_pages = 500,
	};
	const struct firmware *firmware;
	u8 *image = memory + BOOTKC_IMAGE_OFFSET;
	unsigned long test_offset = BOOTKC_IMAGE_BYTES / 2;
	unsigned long i;
	int err;

	if (bytes != SZ_128M)
		return -EINVAL;
	args = kzalloc(sizeof(*args), GFP_KERNEL);
	if (!args)
		return -ENOMEM;
	args->Version = 2;
	args->Revision = 1;
	args->efiMode = 64;
	args->kaddr = base + BOOTKC_IMAGE_OFFSET;
	args->ksize = BOOTKC_IMAGE_BYTES;
	args->kslide = base;
	args->KC_hdrs_vaddr = base + 2 * SZ_1M;
	args->MemoryMap = base + SZ_4K;
	args->MemoryMapSize = sizeof(struct xnu_x86_efi_memory_range);
	args->MemoryMapDescriptorSize = sizeof(struct xnu_x86_efi_memory_range);
	args->deviceTreeP = base + 2 * SZ_4K;
	args->deviceTreeLength = 48;
	args->PhysicalMemorySize = bytes;
	err = xnu_x86_boot_layout_validate(args, &layout);
	kfree(args);
	if (err)
		return err;
	err = request_firmware_direct(&firmware, "lixnu/staged-bootkc.bin", NULL);
	if (err)
		return err;
	if (firmware->size != BOOTKC_IMAGE_BYTES) {
		err = -EINVAL;
		goto out;
	}
	image_written = true;
	for (i = 0; i < BOOTKC_IMAGE_BYTES; i++)
		image[i] = firmware->data[i] ^ 0xff;
	memcpy(image, firmware->data, BOOTKC_IMAGE_BYTES - 1);
	if (!memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES)) {
		err = -EIO;
		goto out;
	}
	image[BOOTKC_IMAGE_BYTES - 1] = firmware->data[BOOTKC_IMAGE_BYTES - 1];
	if (memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES)) {
		err = -EIO;
		goto out;
	}
	image[test_offset] ^= 1;
	if (!memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES)) {
		err = -EIO;
		goto out;
	}
	image[test_offset] ^= 1;
	if (memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES)) {
		err = -EIO;
		goto out;
	}
	pr_info("LIXNU_BOOTKC staged base=%#llx image_bytes=%llu readback=matched omission=detected corruption=detected\n",
		(unsigned long long)base, (unsigned long long)BOOTKC_IMAGE_BYTES);
out:
	release_firmware(firmware);
	return err;
}

static int __init carveout_probe_init(void)
{
	const gfp_t flags = GFP_KERNEL | GFP_DMA32 | __GFP_NOWARN;
	u8 first, last;
	bool intact;
	int err;

	switch (bytes) {
	case SZ_2M:
		memory = alloc_pages_exact(bytes, flags);
		break;
	case SZ_128M:
#ifdef HAVE_CONTIG_PAGES
		{
			struct page *page = alloc_contig_pages(bytes >> PAGE_SHIFT,
						       flags, numa_mem_id(), NULL);

			if (page)
				memory = page_address(page);
		}
		break;
#else
		return -EOPNOTSUPP;
#endif
	default:
		return -EINVAL;
	}
	if (!memory)
		return -ENOMEM;
	base = virt_to_phys(memory);
	if (!base || !IS_ALIGNED(base, SZ_2M) || base > max_base || base >= SZ_4G ||
	    bytes > SZ_4G - base) {
		pr_info("LIXNU_CARVEOUT rejected base=%#llx bytes=%lu max_base=%#lx\n",
			(unsigned long long)base, bytes, max_base);
		release_owned_pages();
		return -ERANGE;
	}

	first = READ_ONCE(memory[0]);
	last = READ_ONCE(memory[bytes - 1]);
	WRITE_ONCE(memory[0], 0x5a);
	WRITE_ONCE(memory[bytes - 1], 0xa5);
	intact = READ_ONCE(memory[0]) == 0x5a && READ_ONCE(memory[bytes - 1]) == 0xa5;
	WRITE_ONCE(memory[0], first);
	WRITE_ONCE(memory[bytes - 1], last);
	if (!intact) {
		release_owned_pages();
		return -EIO;
	}
	if (stage_bootkc && stage_manifest)
		err = -EINVAL;
	else if (stage_bootkc)
		err = stage_bootkc_image();
	else if (stage_manifest)
		err = test_stage_bootkc_manifest(memory, base, bytes, &image_written, manifest_sha256);
	else
		err = 0;
	if (err) {
		pr_info("LIXNU_CARVEOUT stage_failed base=%#llx bytes=%lu error=%d\n",
			(unsigned long long)base, bytes, err);
		release_owned_pages();
		return err;
	}
	pr_info("LIXNU_CARVEOUT acquired base=%#llx bytes=%lu\n",
		(unsigned long long)base, bytes);
	return 0;
}

module_init(carveout_probe_init);
module_exit(release_owned_pages);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Probe Linux-owned x86 physical reservations in a test VM");

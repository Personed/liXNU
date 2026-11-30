// SPDX-License-Identifier: GPL-2.0-only
/* Exercise Linux-owned physical pages in a disposable x86_64 VM. */
#include <linux/gfp.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/topology.h>
#include <linux/sizes.h>
#include <asm/io.h>
#include "bootkc_stage.h"
#include "bootkc_manifest.h"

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
	int err;

	err = test_stage_bootkc(memory, base, bytes, &image_written);
	if (err)
		return err;
	pr_info("LIXNU_BOOTKC staged base=%#llx image_bytes=%lu readback=matched omission=detected corruption=detected\n",
		(unsigned long long)base, BOOTKC_IMAGE_BYTES);
	return 0;
}

static int stage_bootkc_manifest_image(void)
{
	u32 entries = 0;
	int err;

	err = test_stage_bootkc_manifest(memory, base, bytes, &image_written,
					 manifest_sha256, &entries);
	if (err)
		return err;
	pr_info("LIXNU_BOOTKC staged base=%#llx entries=%u image_bytes=%lu copy=matched zero_fill=matched positions=matched end_markers=matched omission=detected corruption=detected\n",
		(unsigned long long)base, entries, BOOTKC_IMAGE_BYTES);
	return 0;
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
	if (!memory) {
		pr_err("LIXNU_CARVEOUT allocation_failed allocator=%s bytes=%lu error=%d\n",
		       bytes == SZ_128M ? "alloc_contig_pages" : "alloc_pages_exact",
		       bytes, -ENOMEM);
		return -ENOMEM;
	}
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
		err = stage_bootkc_manifest_image();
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

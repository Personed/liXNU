// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the exported FKI allocator inside a disposable VM. */
#include <linux/errno.h>
#include <linux/firmware.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include "bootkc_stage.h"
#include "bootkc_manifest.h"
#include "fki.h"

static bool expect_large;
module_param(expect_large, bool, 0400);
static bool copy_image;
module_param(copy_image, bool, 0400);
static bool copy_manifest;
module_param(copy_manifest, bool, 0400);
static char *manifest_sha256;
module_param(manifest_sha256, charp, 0400);
static bool preload_firmware;
module_param(preload_firmware, bool, 0400);

static int exercise_region(unsigned long requested, unsigned long expected)
{
	struct fki_region region = {};
	const unsigned long alignment = expected < BOOTKC_RESERVATION_ALIGN ?
		expected : BOOTKC_RESERVATION_ALIGN;
	unsigned char *data = NULL;
	unsigned long pinned = 0;
	unsigned long i;
	fki_u64 physical = 0;
	bool image_written = false;
	u32 manifest_entries = 0;
	int err;

	err = fki_contig_alloc(requested, &region);
	if (err)
		return err;
	if (!region.va || !region.handle || region.size != expected ||
	    !IS_ALIGNED(region.pa, alignment) || region.pa >= SZ_4G ||
	    region.size > SZ_4G - region.pa || memchr_inv(region.va, 0, expected)) {
		err = -EINVAL;
		goto out;
	}
	data = region.va;
	WRITE_ONCE(data[0], 0x5a);
	WRITE_ONCE(data[expected - 1], 0xa5);
	if (READ_ONCE(data[0]) != 0x5a || READ_ONCE(data[expected - 1]) != 0xa5) {
		err = -EIO;
		goto out;
	}
	if (copy_image && expected == SZ_128M) {
		err = test_stage_bootkc(region.va, region.pa, region.size, &image_written);
		if (err)
			goto out;
		pr_info("LIXNU_FKI_BOOTKC copied pa=%#llx bytes=%lu omission=detected readback=matched\n",
			(unsigned long long)region.pa, BOOTKC_IMAGE_BYTES);
	} else if (copy_manifest && expected == SZ_128M) {
		err = test_stage_bootkc_manifest(region.va, region.pa, region.size,
						 &image_written, manifest_sha256,
						 &manifest_entries);
		if (err)
			goto out;
		pr_info("LIXNU_FKI_BOOTKC manifest pa=%#llx entries=%u copy=matched zero_fill=matched positions=matched end_markers=matched omission=detected corruption=detected\n",
			(unsigned long long)region.pa, manifest_entries);
	}
	pr_info("LIXNU_FKI_CONTIG acquired pa=%#llx bytes=%llu\n",
		(unsigned long long)region.pa, (unsigned long long)region.size);
	physical = region.pa;
	/* Retain a reference to every page so the allocator cannot reuse it. */
	for (i = 0; i < expected; i += PAGE_SIZE) {
		struct page *page = virt_to_page(data + i);

		if (page_ref_count(page) != 1) {
			err = -EIO;
			goto out;
		}
		get_page(page);
		pinned++;
	}
out:
	if (image_written)
		memzero_explicit(data + BOOTKC_IMAGE_OFFSET, BOOTKC_IMAGE_BYTES);
	fki_contig_free(&region);
	for (i = 0; i < pinned; i++) {
		struct page *page = virt_to_page(data + i * PAGE_SIZE);

		if (page_ref_count(page) != 1)
			err = -EIO;
		put_page(page);
	}
	if (!err)
		pr_info("LIXNU_FKI_CONTIG released pa=%#llx pages=%lu refcounts=verified\n",
			(unsigned long long)physical, pinned);
	if (region.va || region.pa || region.size || region.handle)
		return -EIO;
	fki_contig_free(&region);
	return err;
}

static int __init fki_contig_probe_init(void)
{
	const struct firmware *collection = NULL, *manifest = NULL;
	struct fki_region untouched = { .pa = 123, .size = 456 };
	int err = 0, i;

	if ((copy_image && copy_manifest) || (preload_firmware && !copy_manifest))
		return -EINVAL;
	if (preload_firmware) {
		err = request_firmware_direct(&collection, "lixnu/bootkc-collection.bin", NULL);
		if (err)
			return err;
		err = request_firmware_direct(&manifest, "lixnu/bootkc-manifest.bin", NULL);
		if (err)
			goto out;
		if (!collection->size || !manifest->size) {
			err = -EINVAL;
			goto out;
		}
		pr_info("LIXNU_FKI_BOOTKC firmware_preloaded collection_bytes=%zu manifest_bytes=%zu\n",
			collection->size, manifest->size);
	}
	if (fki_contig_alloc(0, &untouched) != -EINVAL ||
	    fki_contig_alloc(1, NULL) != -EINVAL ||
	    fki_contig_alloc(SZ_2G + 1UL, &untouched) != -E2BIG ||
	    untouched.pa != 123 || untouched.size != 456) {
		err = -EINVAL;
		goto out;
	}

	err = exercise_region(PAGE_SIZE - 1, PAGE_SIZE);
	if (err)
		goto out;
	for (i = 0; i < 2; i++) {
		err = exercise_region(SZ_1M + 1, SZ_2M);
		if (err)
			goto out;
	}
	if (expect_large) {
		for (i = 0; i < 2; i++) {
			err = exercise_region(80 * SZ_1M, SZ_128M);
			if (err)
				goto out;
		}
	} else {
		err = fki_contig_alloc(80 * SZ_1M, &untouched);
		if (err != -EOPNOTSUPP || untouched.pa != 123 || untouched.size != 456) {
			err = -EINVAL;
			goto out;
		}
		pr_info("LIXNU_FKI_CONTIG large_unavailable\n");
		err = exercise_region(SZ_1M + 1, SZ_2M);
		if (err)
			goto out;
	}
	pr_info("LIXNU_FKI_CONTIG_VM_PASS\n");
out:
	if (manifest)
		release_firmware(manifest);
	if (collection)
		release_firmware(collection);
	return err;
}

static void __exit fki_contig_probe_exit(void) {}
module_init(fki_contig_probe_init);
module_exit(fki_contig_probe_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Exercise the x86 FKI contiguous allocator in a test VM");

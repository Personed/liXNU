// SPDX-License-Identifier: GPL-2.0-only
/* Disposable-VM lease-backed BootKC and boot metadata staging validation. */
#include <linux/errno.h>
#include <linux/gfp.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/lixnu_boot_reserve.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/random.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include "bootkc_stage.h"
#include "bootkc_manifest.h"
#include "bootkc_pte.h"
#include "x86_64_boot_args.h"

#define RESERVE_BYTES SZ_128M
#define RESERVE_LIMIT 0x3e800000ULL

static bool small_control;
module_param(small_control, bool, 0400);
static bool stage_whole;
module_param(stage_whole, bool, 0400);
static bool zero_init_fail;
module_param(zero_init_fail, bool, 0400);
static bool stage_manifest;
module_param(stage_manifest, bool, 0400);
static bool manifest_fail_dirty;
module_param(manifest_fail_dirty, bool, 0400);
static bool stage_pte;
module_param(stage_pte, bool, 0400);
static bool pte_fail_after_write;
module_param(pte_fail_after_write, bool, 0400);
static bool pte_fail_scrub;
module_param(pte_fail_scrub, bool, 0400);
static bool stage_seed;
module_param(stage_seed, bool, 0400);
static bool seed_fail_after_write;
module_param(seed_fail_after_write, bool, 0400);
static char *whole_sha256;
module_param(whole_sha256, charp, 0400);
static char *manifest_sha256;
module_param(manifest_sha256, charp, 0400);

struct seed_draw {
	unsigned int calls;
	size_t bytes;
	u8 sample[XNU_X86_HOSTED_SEED_BYTES];
};

static struct seed_draw *active_seed_draw;

/* Interposed only in this disposable probe's boot-args object. */
void lixnu_test_get_random_bytes(void *buf, size_t len);
void lixnu_test_get_random_bytes(void *buf, size_t len)
{
	get_random_bytes(buf, len);
	if (!active_seed_draw)
		return;
	active_seed_draw->calls++;
	active_seed_draw->bytes = len;
	if (len == sizeof(active_seed_draw->sample))
		memcpy(active_seed_draw->sample, buf, len);
}


static int validate_lease(const struct lixnu_boot_lease *lease)
{
	unsigned long pfn, end_pfn;

	if (lease->start < PAGE_SIZE || lease->start % BOOTKC_RESERVATION_ALIGN ||
	    lease->size != RESERVE_BYTES || !lease->generation ||
	    lease->start > RESERVE_LIMIT - lease->size)
		return -ERANGE;
	end_pfn = (lease->start + lease->size) >> PAGE_SHIFT;
	for (pfn = lease->start >> PAGE_SHIFT; pfn < end_pfn; pfn++)
		if (!pfn_valid(pfn) || !PageReserved(pfn_to_page(pfn)))
			return -EFAULT;
	return 0;
}

static int small_allocation_control(void)
{
	struct lixnu_boot_lease lease;
	void *page, *large;
	int err;

	page = alloc_pages_exact(SZ_4K, GFP_KERNEL | GFP_DMA32 | __GFP_NOWARN);
	large = alloc_pages_exact(SZ_2M, GFP_KERNEL | GFP_DMA32 | __GFP_NOWARN);
	if (!page || !large) {
		err = -ENOMEM;
		goto out;
	}
	memset(page, 0xa5, SZ_4K);
	memset(large, 0x5a, SZ_2M);
	err = memchr_inv(page, 0xa5, SZ_4K) || memchr_inv(large, 0x5a, SZ_2M) ?
		-EIO : 0;
out:
	if (large)
		free_pages_exact(large, SZ_2M);
	if (page)
		free_pages_exact(page, SZ_4K);
	if (err)
		return err;
	err = lixnu_boot_reserve_acquire(&lease);
	if (err)
		return err;
	if (validate_lease(&lease)) {
		lixnu_boot_reserve_release(&lease);
		return -ERANGE;
	}
	{
		struct lixnu_boot_lease misaligned = lease;

		misaligned.start += SZ_1M;
		if (validate_lease(&misaligned) != -ERANGE) {
			lixnu_boot_reserve_release(&lease);
			return -EINVAL;
		}
		pr_info("LIXNU_BOOT_STAGE alignment_negative result=refused\n");
	}
	err = lixnu_boot_reserve_release(&lease);
	if (err)
		return err;
	pr_info("LIXNU_BOOT_STAGE small_control result=pass lease_pa=%#llx generation=%llu\n",
		(unsigned long long)lease.start, (unsigned long long)lease.generation);
	return 0;
}

static int stage_hosted_seed(void *mapping, const struct lixnu_boot_lease *lease, bool *written)
{
	const unsigned long adt_offset = 2 * PAGE_SIZE;
	const unsigned int seed_offset = XNU_X86_HOSTED_SEED_ADT_BYTES -
		XNU_X86_HOSTED_SEED_BYTES;
	struct seed_draw draw = {};
	u8 *adt = (u8 *)mapping + adt_offset;
	bool fresh;
	int err;

	active_seed_draw = &draw;
	err = xnu_x86_boot_device_tree_prepare_seed(adt, XNU_X86_HOSTED_SEED_ADT_BYTES);
	active_seed_draw = NULL;
	fresh = draw.calls == 1 && draw.bytes == sizeof(draw.sample) &&
		!memcmp(adt + seed_offset, draw.sample, sizeof(draw.sample));
	memzero_explicit(draw.sample, sizeof(draw.sample));
	if (err)
		return err;
	*written = true;
	if (!fresh)
		return -EINVAL;
	err = xnu_x86_boot_device_tree_validate_seed(adt, XNU_X86_HOSTED_SEED_ADT_BYTES);
	if (err)
		return err;
	if (memchr_inv(mapping, 0, adt_offset) ||
	    memchr_inv(adt + XNU_X86_HOSTED_SEED_ADT_BYTES, 0,
		       lease->size - adt_offset - XNU_X86_HOSTED_SEED_ADT_BYTES))
		return -EIO;
	pr_info("LIXNU_BOOT_STAGE seed_prepared pa=%#llx generation=%llu bytes=%zu rng_draws=%u\n",
		(unsigned long long)lease->start, (unsigned long long)lease->generation,
		draw.bytes, draw.calls);
	if (seed_fail_after_write) {
		/* Rename the seed property without changing the node layout or seed. */
		const unsigned int key = XNU_X86_HOSTED_SEED_ADT_BYTES -
			XNU_X86_HOSTED_SEED_BYTES - sizeof(u32) - 32;

		adt[key] ^= 1;
		if (xnu_x86_boot_device_tree_validate_seed(adt, XNU_X86_HOSTED_SEED_ADT_BYTES) != -ENOEXEC)
			return -EINVAL;
		return -EIO;
	}
	return 0;
}

static int staging_init(void)
{
	struct lixnu_boot_lease lease, concurrent, stale;
	const char *mode;
	const char *quarantine_reason = NULL;
	bool written = false, refusal_dirty = false;
	u32 entries = 0;
	void *mapping;
	int err, scrub_err = 0, release_err;

	err = lixnu_boot_reserve_acquire(&lease);
	if (err) {
		pr_info("LIXNU_BOOT_STAGE lease_failed error=%d\n", err);
		return err;
	}
	pr_info("LIXNU_BOOT_STAGE lease_acquired pa=%#llx generation=%llu\n",
		(unsigned long long)lease.start, (unsigned long long)lease.generation);

	err = lixnu_boot_reserve_acquire(&concurrent);
	if (err != -EBUSY) {
		if (!err)
			lixnu_boot_reserve_release(&concurrent);
		err = -EINVAL;
		goto release;
	}
	stale = lease;
	stale.generation++;
	if (lixnu_boot_reserve_release(&stale) != -ESTALE) {
		err = -EINVAL;
		goto release;
	}
	if (stage_pte)
		pr_info("LIXNU_BOOT_PTE stale_generation pa=%#llx generation=%llu result=refused\n",
			(unsigned long long)lease.start, (unsigned long long)lease.generation);
	err = validate_lease(&lease);
	if (!err && !stage_seed)
		err = bootkc_validate_pinned_layout(lease.start, lease.size);
	if (err) {
		pr_info("LIXNU_BOOT_STAGE validation_failed pa=%#llx generation=%llu error=%d\n",
			(unsigned long long)lease.start, (unsigned long long)lease.generation, err);
		goto release;
	}
	pr_info("LIXNU_BOOT_STAGE layout_validated pa=%#llx generation=%llu\n",
		(unsigned long long)lease.start, (unsigned long long)lease.generation);
	if (stage_pte) {
		err = bootkc_pte_validate_placement(lease.start, lease.size, lease.generation);
		if (err) {
			pr_info("LIXNU_BOOT_STAGE validation_failed pa=%#llx generation=%llu error=%d\n",
				(unsigned long long)lease.start, (unsigned long long)lease.generation, err);
			goto release;
		}
	}
	mapping = memremap(lease.start, lease.size, MEMREMAP_WB);
	if (!mapping) {
		err = -ENOMEM;
		goto release;
	}
	memset(mapping, 0, lease.size);
	if (zero_init_fail)
		((u8 *)mapping)[lease.size - 1] = 1;
	if (memchr_inv(mapping, 0, lease.size)) {
		err = -EIO;
		pr_info("LIXNU_BOOT_STAGE zero_init_failed pa=%#llx generation=%llu error=%d\n",
			(unsigned long long)lease.start, (unsigned long long)lease.generation, err);
		quarantine_reason = "zero-init";
		goto unmap;
	}
	pr_info("LIXNU_BOOT_STAGE zero_init pa=%#llx generation=%llu state=zeroed\n",
		(unsigned long long)lease.start, (unsigned long long)lease.generation);

	if (stage_whole) {
		mode = "whole";
		err = test_stage_bootkc_digest(mapping, lease.start, lease.size, &written,
						   whole_sha256);
	} else if (stage_pte) {
		mode = "pte";
		written = true;
		err = test_validate_bootkc_ptes(mapping, lease.start, lease.size,
					      lease.generation, whole_sha256,
					      pte_fail_after_write);
	} else if (stage_seed) {
		mode = "seed";
		err = stage_hosted_seed(mapping, &lease, &written);
	} else {
		mode = "manifest";
		err = test_stage_bootkc_manifest(mapping, lease.start, lease.size, &written,
						 manifest_sha256, &entries);
	}
	if (!written) {
		/* Model a stray write the staging routine failed to report. */
		if (err && manifest_fail_dirty)
			((u8 *)mapping)[lease.size - 1] = 1;
		refusal_dirty = memchr_inv(mapping, 0, lease.size) != NULL;
		if (refusal_dirty || !err)
			err = -EIO;
	}
	if (err) {
		pr_info("LIXNU_BOOT_STAGE stage_failed pa=%#llx generation=%llu mode=%s error=%d written=%u\n",
			(unsigned long long)lease.start, (unsigned long long)lease.generation,
			mode, err, written);
	} else {
		pr_info("LIXNU_BOOT_STAGE staged pa=%#llx generation=%llu mode=%s entries=%u\n",
			(unsigned long long)lease.start, (unsigned long long)lease.generation,
			mode, entries);
	}

	if (!written)
		pr_info("LIXNU_BOOT_STAGE refusal_checked pa=%#llx generation=%llu state=%s\n",
			(unsigned long long)lease.start, (unsigned long long)lease.generation,
			refusal_dirty ? "dirty" : "unchanged");
	if (written || refusal_dirty) {
		memzero_explicit(mapping, lease.size);
		if (pte_fail_scrub)
			((u8 *)mapping)[lease.size - 1] = 1;
		scrub_err = memchr_inv(mapping, 0, lease.size) ? -EIO : 0;
		if (scrub_err) {
			pr_info("LIXNU_BOOT_STAGE scrub_failed pa=%#llx generation=%llu error=%d\n",
				(unsigned long long)lease.start, (unsigned long long)lease.generation, scrub_err);
			quarantine_reason = "scrub";
		} else {
			pr_info("LIXNU_BOOT_STAGE scrubbed pa=%#llx generation=%llu\n",
				(unsigned long long)lease.start, (unsigned long long)lease.generation);
		}
		if (!err)
			err = scrub_err;
	}
unmap:
	memunmap(mapping);
release:
	if (quarantine_reason) {
		pr_info("LIXNU_BOOT_STAGE lease_quarantined pa=%#llx generation=%llu reason=%s\n",
			(unsigned long long)lease.start, (unsigned long long)lease.generation,
			quarantine_reason);
		return err;
	}
	release_err = lixnu_boot_reserve_release(&lease);
	if (release_err)
		pr_info("LIXNU_BOOT_STAGE lease_release_failed pa=%#llx generation=%llu error=%d\n",
			(unsigned long long)lease.start, (unsigned long long)lease.generation,
			release_err);
	else
		pr_info("LIXNU_BOOT_STAGE lease_released pa=%#llx generation=%llu\n",
			(unsigned long long)lease.start, (unsigned long long)lease.generation);
	if (err)
		return err;
	return release_err;
}

static int __init lixnu_boot_stage_test_init(void)
{
	unsigned int modes = small_control + stage_whole + stage_manifest + stage_pte + stage_seed;

	if (modes != 1 || ((pte_fail_after_write || pte_fail_scrub) && !stage_pte) ||
	    (seed_fail_after_write && !stage_seed) ||
	    (zero_init_fail && !stage_whole) ||
	    (manifest_fail_dirty && !stage_manifest) ||
	    (stage_manifest && !manifest_sha256) ||
	    ((stage_whole || stage_pte) && !whole_sha256))
		return -EINVAL;
	if (small_control)
		return small_allocation_control();
	return staging_init();
}

static void __exit lixnu_boot_stage_test_exit(void) { }
module_init(lixnu_boot_stage_test_init);
module_exit(lixnu_boot_stage_test_exit);
MODULE_LICENSE("GPL");

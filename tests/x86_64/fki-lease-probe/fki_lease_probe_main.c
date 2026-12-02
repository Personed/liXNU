// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the compile-time lease-backed FKI fallback in a disposable VM. */
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/lixnu_boot_reserve.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include "boot_metadata_preflight.h"
#include "fki.h"

static bool small_control;
module_param(small_control, bool, 0400);
static bool exact_large;
module_param(exact_large, bool, 0400);
static bool stale_reassigned;
module_param(stale_reassigned, bool, 0400);

static int exercise_stale_reassigned(void)
{
	struct lixnu_boot_lease previous, displaced, new_lease, probe;
	struct fki_region region = {};
	void *mapping;
	int err;

	err = lixnu_boot_reserve_acquire(&previous);
	if (err || lixnu_boot_reserve_release(&previous))
		return -EINVAL;
	err = fki_contig_alloc(SZ_128M, &region);
	if (err)
		return err;
	/* Simulate a broken kernel client returning the FKI lease out of band. */
	displaced = previous;
	displaced.generation++;
	if (lixnu_boot_reserve_release(&displaced) ||
	    lixnu_boot_reserve_acquire(&new_lease))
		return -EINVAL;
	mapping = memremap(new_lease.start, new_lease.size, MEMREMAP_WB);
	if (!mapping)
		return -ENOMEM;
	memset(mapping, 0x6b, new_lease.size);
	fki_contig_free(&region);
	err = region.va || region.pa || region.size || region.handle ||
	      lixnu_boot_reserve_acquire(&probe) != -EBUSY ||
	      memchr_inv(mapping, 0x6b, new_lease.size) ? -EIO : 0;
	memzero_explicit(mapping, new_lease.size);
	memunmap(mapping);
	if (lixnu_boot_reserve_release(&new_lease) || err)
		return -EIO;
	pr_info("LIXNU_FKI_LEASE_PROBE stale_reassigned=untouched\n");
	return 0;
}

static int exercise_small(unsigned long size)
{
	struct fki_region region = {};
	unsigned char *data;
	int err;

	err = fki_contig_alloc(size, &region);
	if (err)
		return err;
	if (!region.va || region.size != size || memchr_inv(region.va, 0, size)) {
		err = -EIO;
		goto out;
	}
	data = region.va;
	WRITE_ONCE(data[0], 0x5a);
	WRITE_ONCE(data[size - 1], 0xa5);
	if (READ_ONCE(data[0]) != 0x5a || READ_ONCE(data[size - 1]) != 0xa5)
		err = -EIO;
out:
	fki_contig_free(&region);
	return err;
}


static int negative_cleanup_result(int alloc_err)
{
	struct lixnu_boot_lease lease;
	int err;

	err = lixnu_boot_reserve_acquire(&lease);
	if (alloc_err == -ENODEV) {
		if (err != -ENODEV)
			goto invalid;
	} else {
		if (err)
			return -EINVAL;
		if (lixnu_boot_reserve_release(&lease))
			return -EINVAL;
	}
	pr_info("LIXNU_FKI_LEASE_PROBE negative_cleanup result=pass\n");
	return alloc_err;
invalid:
	if (!err)
		lixnu_boot_reserve_release(&lease);
	return -EINVAL;
}

static int exercise_lease(void)
{
	struct lixnu_boot_lease lease;
	struct fki_region region = {};
	struct fki_region second = {};
	unsigned char *data;
	int err;

	err = exercise_small(SZ_4K);
	if (err)
		return err;
	err = exercise_small(SZ_2M);
	if (err)
		return err;
	pr_info("LIXNU_FKI_LEASE_PROBE small_control result=pass\n");

	err = fki_contig_alloc(80 * SZ_1M, &region);
	if (err != -EOPNOTSUPP || region.va || region.pa || region.size || region.handle)
		return -EINVAL;
	pr_info("LIXNU_FKI_LEASE_PROBE rounded_control result=pass\n");

	err = fki_contig_alloc(SZ_128M, &region);
	if (err)
		return negative_cleanup_result(err);
	if (!region.va || region.pa == 0 || region.size != SZ_128M ||
	    !IS_ALIGNED(region.pa, SZ_2M) || memchr_inv(region.va, 0, SZ_128M)) {
		err = -EINVAL;
		goto out;
	}
	err = lixnu_boot_reserve_acquire(&lease);
	if (err != -EBUSY) {
		if (!err)
			lixnu_boot_reserve_release(&lease);
		err = -EINVAL;
		goto out;
	}
	err = fki_contig_alloc(SZ_128M, &second);
	if (err != -EBUSY || second.va || second.pa || second.size || second.handle) {
		if (!err)
			fki_contig_free(&second);
		err = -EINVAL;
		goto out;
	}
	err = 0;
	err = fki_lease_boot_metadata_preflight(&region);
	if (err) {
		pr_err("LIXNU_FKI_BOOT_METADATA_PREFLIGHT failed err=%d; releasing lease\n", err);
		goto out;
	}
	data = region.va;
	WRITE_ONCE(data[0], 0x5a);
	WRITE_ONCE(data[SZ_128M - 1], 0xa5);
	if (READ_ONCE(data[0]) != 0x5a || READ_ONCE(data[SZ_128M - 1]) != 0xa5) {
		err = -EIO;
		goto out;
	}
	pr_info("LIXNU_FKI_LEASE_PROBE writeback pa=%#llx result=pass\n",
		(unsigned long long)region.pa);
out:
	fki_contig_free(&region);
	if (err)
		return err;
	err = lixnu_boot_reserve_acquire(&lease);
	if (err)
		return err;
	pr_info("LIXNU_FKI_LEASE_PROBE post_release pa=%#llx generation=%llu\n",
		(unsigned long long)lease.start, (unsigned long long)lease.generation);
	return lixnu_boot_reserve_release(&lease);
}

static int __init fki_lease_probe_init(void)
{
	if (stale_reassigned)
		return (small_control || exact_large) ? -EINVAL : exercise_stale_reassigned();
	if (small_control == exact_large)
		return -EINVAL;
	if (small_control)
		return exercise_small(SZ_4K) ?: exercise_small(SZ_2M);
	return exercise_lease();
}

static void __exit fki_lease_probe_exit(void) { }
module_init(fki_lease_probe_init);
module_exit(fki_lease_probe_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Validate the bounded lease-backed x86 FKI fallback");

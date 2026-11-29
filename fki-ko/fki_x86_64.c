// SPDX-License-Identifier: GPL-2.0-only
/*
 * Foreign kernel interface: x86_64 host services and stack boundary.
 *
 * This backend does not yet enter or execute XNU. It supplies the first
 * Linux-side hooks for the x86_64 FKI port; the XNU world switch, address-space
 * isolation, and fault delivery are separate work.
 */
#include "fki.h"
#include "fki_internal.h"
#include <linux/err.h>
#include <linux/gfp.h>
#include <linux/log2.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/sched/task_stack.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/timekeeping.h>
#include <linux/topology.h>
#include <asm/fpu/api.h>
#include <asm/io.h>
#ifdef FKI_HAVE_LIXNU_BOOT_RESERVE
#include <linux/io.h>
#include <linux/lixnu_boot_reserve.h>
#endif

#define FKI_ALT_STACK_ORDER get_order(2 * THREAD_SIZE)
#define FKI_ALT_STACK_SIZE (PAGE_SIZE << FKI_ALT_STACK_ORDER)

static void *fki_alt_stack[NR_CPUS];

struct fki_x86_contig_allocation {
	void *address;
	unsigned long size;
	bool large;
#ifdef FKI_HAVE_LIXNU_BOOT_RESERVE
	bool lease_backed;
	struct lixnu_boot_lease lease;
#endif
};

#ifdef FKI_HAVE_LIXNU_BOOT_RESERVE
#define FKI_BOOTKC_BYTES SZ_128M
#define FKI_BOOTKC_IMAGE_BYTES 0x4078000UL
#define FKI_BOOTKC_IMAGE_OFFSET SZ_1M
#define FKI_BOOTKC_ALIGN SZ_2M

static int fki_validate_bootkc_layout(u64 base, u64 bytes)
{
	u64 image_start, image_end, first_free, bootstrap_end;
	u64 fixed_bytes, mapped_limit, physmap_l2, physmap_l3, dblmap_l1, table_bytes;

	if (bytes != FKI_BOOTKC_BYTES || !base ||
	    !IS_ALIGNED(base, FKI_BOOTKC_ALIGN) || base > U32_MAX - 2 * SZ_1M)
		return -EINVAL;
	if (base > U64_MAX - bytes)
		return -ERANGE;
	image_start = base + FKI_BOOTKC_IMAGE_OFFSET;
	if (image_start < base || image_start > base + bytes ||
	    FKI_BOOTKC_IMAGE_BYTES > base + bytes - image_start)
		return -ERANGE;
	image_end = image_start + FKI_BOOTKC_IMAGE_BYTES;
	first_free = PAGE_ALIGN(image_end);
	if (first_free < image_end || first_free > U64_MAX - 0x203000)
		return -ERANGE;
	bootstrap_end = first_free + 0x203000;
	if (bootstrap_end > base + bytes)
		return -ERANGE;
	/* Boot args, one memory-map page, and the small ADT span precede the image. */
	if (base + 2 * SZ_4K + 48 > image_start)
		return -ERANGE;
	fixed_bytes = (500 + 4 + 2) * PAGE_SIZE;
	mapped_limit = 500ULL * 512 * PAGE_SIZE;
	physmap_l2 = bytes / SZ_1G + 4;
	if (bytes % SZ_1G)
		physmap_l2++;
	physmap_l3 = (physmap_l2 + 255 + 511) / 512;
	dblmap_l1 = SZ_1M / SZ_2M;
	if (SZ_1M % SZ_2M)
		dblmap_l1++;
	table_bytes = fixed_bytes +
		(physmap_l2 + physmap_l3 + dblmap_l1 + 2) * PAGE_SIZE;
	if (table_bytes > 0x203000 || first_free + fixed_bytes > mapped_limit)
		return -ERANGE;
	return 0;
}

static int fki_validate_bootkc_lease(const struct lixnu_boot_lease *lease)
{
	unsigned long pfn, end_pfn;

	if (lease->start < PAGE_SIZE || lease->start % FKI_BOOTKC_ALIGN ||
	    lease->size != FKI_BOOTKC_BYTES || !lease->generation ||
	    lease->start > SZ_4G - lease->size)
		return -ERANGE;
	end_pfn = (lease->start + lease->size) >> PAGE_SHIFT;
	for (pfn = lease->start >> PAGE_SHIFT; pfn < end_pfn; pfn++)
		if (!pfn_valid(pfn) || !PageReserved(pfn_to_page(pfn)))
			return -EFAULT;
	return fki_validate_bootkc_layout(lease->start, lease->size);
}

static int fki_bootkc_lease_alloc(struct fki_x86_contig_allocation *allocation,
					 void **address, phys_addr_t *physical)
{
	struct lixnu_boot_lease lease;
	void *mapping;
	int err, release_err;

	err = lixnu_boot_reserve_acquire(&lease);
	if (err)
		return err;
	err = fki_validate_bootkc_lease(&lease);
	if (err)
		goto release;
	mapping = memremap(lease.start, lease.size, MEMREMAP_WB);
	if (!mapping) {
		err = -ENOMEM;
		goto release;
	}
	memset(mapping, 0, lease.size);
	if (memchr_inv(mapping, 0, lease.size)) {
		memunmap(mapping);
		err = -EIO;
		goto release;
	}
	allocation->lease = lease;
	allocation->lease_backed = true;
	pr_info("LIXNU_FKI_LEASE acquired pa=%#llx generation=%llu\n",
		(unsigned long long)lease.start, (unsigned long long)lease.generation);
	*address = mapping;
	*physical = lease.start;
	return 0;
release:
	release_err = lixnu_boot_reserve_release(&lease);
	if (release_err && !err)
		err = release_err;
	return err;
}
#endif

int fki_contig_alloc(unsigned long size, struct fki_region *region)
{
	const gfp_t flags = GFP_KERNEL | GFP_DMA32 | __GFP_NOWARN;
	struct fki_x86_contig_allocation *allocation;
	unsigned long rounded;
	phys_addr_t physical;
	void *address = NULL;

	if (!region || !size)
		return -EINVAL;
	/* A larger power-of-two request cannot fit below 4 GiB at a nonzero PA. */
	if (size > SZ_2G)
		return -E2BIG;
	rounded = roundup_pow_of_two(max(size, PAGE_SIZE));
#if !defined(FKI_HAVE_ALLOC_CONTIG_PAGES) && !defined(FKI_HAVE_LIXNU_BOOT_RESERVE)
	if (rounded > SZ_2M)
		return -EOPNOTSUPP;
#endif
#ifdef FKI_HAVE_LIXNU_BOOT_RESERVE
	if (rounded > SZ_2M && size != FKI_BOOTKC_BYTES)
		return -EOPNOTSUPP;
#endif
	allocation = kzalloc(sizeof(*allocation), GFP_KERNEL);
	if (!allocation)
		return -ENOMEM;
	if (rounded <= SZ_2M) {
		address = alloc_pages_exact(rounded, flags);
	} else {
#ifdef FKI_HAVE_ALLOC_CONTIG_PAGES
		struct page *page = alloc_contig_pages(rounded >> PAGE_SHIFT, flags,
						       numa_mem_id(), NULL);

		if (page) {
			address = page_address(page);
			if (!address)
				free_contig_range(page_to_pfn(page), rounded >> PAGE_SHIFT);
		}
#elif defined(FKI_HAVE_LIXNU_BOOT_RESERVE)
		int err = fki_bootkc_lease_alloc(allocation, &address, &physical);

		if (err) {
			kfree(allocation);
			return err;
		}
#endif
	}
	if (!address) {
		kfree(allocation);
		return -ENOMEM;
	}
#ifdef FKI_HAVE_LIXNU_BOOT_RESERVE
	if (!allocation->lease_backed)
#endif
		physical = virt_to_phys(address);
	if (physical >= SZ_4G || rounded > SZ_4G - physical) {
#ifdef FKI_HAVE_LIXNU_BOOT_RESERVE
		if (allocation->lease_backed) {
			memunmap(address);
			lixnu_boot_reserve_release(&allocation->lease);
			kfree(allocation);
			return -ERANGE;
		}
#endif
#ifdef FKI_HAVE_ALLOC_CONTIG_PAGES
		if (rounded > SZ_2M)
			free_contig_range(PHYS_PFN(physical), rounded >> PAGE_SHIFT);
		else
#endif
			free_pages_exact(address, rounded);
		kfree(allocation);
		return -ERANGE;
	}
#ifdef FKI_HAVE_LIXNU_BOOT_RESERVE
	if (!allocation->lease_backed)
#endif
		memset(address, 0, rounded);
	allocation->address = address;
	allocation->size = rounded;
	allocation->large = rounded > SZ_2M;
	*region = (struct fki_region) {
		.va = address,
		.pa = physical,
		.size = rounded,
		.handle = allocation,
	};
	return 0;
}
EXPORT_SYMBOL(fki_contig_alloc);

void fki_contig_free(struct fki_region *region)
{
	struct fki_x86_contig_allocation *allocation;

	if (!region)
		return;
	allocation = xchg(&region->handle, NULL);
	if (!allocation)
		return;
#ifdef FKI_HAVE_LIXNU_BOOT_RESERVE
	if (allocation->lease_backed) {
		int release_err;

		memset(allocation->address, 0, allocation->size);
		if (memchr_inv(allocation->address, 0, allocation->size)) {
			pr_err("fki: lease-backed scrub verification failed; lease retained\n");
			kfree(allocation);
			region->va = NULL;
			region->pa = 0;
			region->size = 0;
			return;
		}
		memunmap(allocation->address);
		release_err = lixnu_boot_reserve_release(&allocation->lease);
		if (release_err)
			pr_err("fki: lease release failed: %d\n", release_err);
		else
			pr_info("LIXNU_FKI_LEASE released pa=%#llx generation=%llu scrub=verified\n",
				(unsigned long long)allocation->lease.start,
				(unsigned long long)allocation->lease.generation);
		kfree(allocation);
		region->va = NULL;
		region->pa = 0;
		region->size = 0;
		return;
	}
#endif
#ifdef FKI_HAVE_ALLOC_CONTIG_PAGES
	if (allocation->large)
		free_contig_range(page_to_pfn(virt_to_page(allocation->address)),
				  allocation->size >> PAGE_SHIFT);
	else
#endif
		free_pages_exact(allocation->address, allocation->size);
	kfree(allocation);
	region->va = NULL;
	region->pa = 0;
	region->size = 0;
}
EXPORT_SYMBOL(fki_contig_free);

unsigned long fki_caps(void)
{
	/* No x86_64 XNU execution or isolated user-context capability is exposed yet. */
	return 0;
}
EXPORT_SYMBOL(fki_caps);

int fki_cpu_id(void)
{
	return smp_processor_id();
}
EXPORT_SYMBOL(fki_cpu_id);

fki_u64 fki_counter_frequency(void)
{
	/* fki_counter() is CLOCK_MONOTONIC_RAW nanoseconds. */
	return 1000000000ULL;
}
EXPORT_SYMBOL(fki_counter_frequency);

fki_u64 fki_counter(void)
{
	return ktime_get_raw_ns();
}
EXPORT_SYMBOL(fki_counter);

void fki_fpsimd_forget(void)
{
	/* Save the Linux task's xstate before a future foreign context may use FPU/SIMD. */
	kernel_fpu_begin();
	kernel_fpu_end();
}

static bool fki_stack_contains(unsigned long sp, const void *base, unsigned long size)
{
	unsigned long lo = (unsigned long)base;

	return base && sp >= lo && sp - lo < size;
}

void fki_run_on_stack(void (*fn)(void *), void *arg, void *top);

void fki_arch_linux_runs(void (*fn)(void *), void *arg)
{
	unsigned long sp;
	int cpu = smp_processor_id();
	void *task_stack = task_stack_page(current);

	asm volatile("mov %%rsp, %0" : "=r"(sp));
	if (fki_stack_contains(sp, task_stack, THREAD_SIZE) ||
	    fki_stack_contains(sp, fki_alt_stack[cpu], FKI_ALT_STACK_SIZE)) {
		fn(arg);
		return;
	}
	/* fki_arch_init() guarantees one alternate Linux stack per possible CPU. */
	BUG_ON(!fki_alt_stack[cpu]);
	fki_run_on_stack(fn, arg, (char *)fki_alt_stack[cpu] + FKI_ALT_STACK_SIZE);
}

static void fki_free_alt_stacks(void)
{
	int cpu;

	for_each_possible_cpu(cpu) {
		if (fki_alt_stack[cpu])
			free_pages((unsigned long)fki_alt_stack[cpu], FKI_ALT_STACK_ORDER);
		fki_alt_stack[cpu] = NULL;
	}
}

int fki_arch_init(void)
{
	int cpu;

	for_each_possible_cpu(cpu) {
		struct page *pg = alloc_pages(GFP_KERNEL | __GFP_ZERO, FKI_ALT_STACK_ORDER);

		if (!pg) {
			fki_free_alt_stacks();
			return -ENOMEM;
		}
		fki_alt_stack[cpu] = page_address(pg);
	}
	return 0;
}

void fki_arch_exit(void)
{
	fki_free_alt_stacks();
}

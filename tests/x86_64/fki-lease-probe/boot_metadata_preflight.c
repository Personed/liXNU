// SPDX-License-Identifier: GPL-2.0-only
/*
 * Test-only composition of source-pinned BootArgs/layout/EFI metadata in an
 * FKI lease, plus a bounded PTD fixture. This is not a boot handoff: no image
 * is staged, no CR3 is read or written, and no XNU code or IdlePML4 is entered
 * or inspected.
 */
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/printk.h>
#include <linux/sizes.h>
#include <linux/string.h>

#include "boot_metadata_preflight.h"
#include "x86_64_boot_args.h"
#include "x86_64_boot_layout.h"
#include "x86_64_boot_memory_map.h"
#include "x86_64_boot_ptd.h"

#define PREFLIGHT_BOOTSTRAP_BYTES 0x203000ULL
#define PREFLIGHT_HIB_BYTES SZ_1M
#define PREFLIGHT_KERNEL_OFFSET SZ_1M
#define PREFLIGHT_KERNEL_BYTES SZ_2M
#define PREFLIGHT_UNVALIDATED_TREE_BYTES 48U
#define PREFLIGHT_PUBLIC_XNU_NKPT 500U

static int check_lease_ptd_fixture(const xnu_boot_u64 *entries,
				   xnu_boot_u64 owned_pa,
				   xnu_boot_u64 owned_bytes,
				   unsigned int *entries_checked,
				   unsigned int *mapped_entries)
{
	const xnu_boot_u64 leaf_bytes = XNU_X86_BOOT_PTD_LEAF_BYTES;
	const xnu_boot_u64 end = owned_pa + owned_bytes;
	unsigned int i;

	*entries_checked = 0;
	*mapped_entries = 0;
	for (i = 0; i < XNU_X86_BOOT_PTD_ENTRIES; i++) {
		xnu_boot_u64 pa = (xnu_boot_u64)i * leaf_bytes;
		xnu_boot_u64 expected = pa >= owned_pa && pa < end ? pa | 0x83 : 0;

		(*entries_checked)++;
		if (expected)
			(*mapped_entries)++;
		if (entries[i] != expected)
			return -EIO;
	}
	return 0;
}

int fki_lease_boot_metadata_preflight(const struct fki_region *region)
{
	const unsigned long map_bytes =
		XNU_X86_OWNED_EFI_MAP_ENTRIES * sizeof(struct xnu_x86_efi_memory_range);
	const unsigned long ptd_bytes =
		XNU_X86_BOOT_PTD_ENTRIES * sizeof(xnu_boot_u64);
	struct xnu_x86_efi_memory_range *map;
	struct xnu_x86_boot_args *args;
	struct xnu_x86_boot_args_core core;
	struct xnu_x86_boot_layout layout;
	xnu_boot_u64 *lease_ptd_fixture;
	xnu_boot_u64 owned_end, image_end, first_usable;
	xnu_boot_u64 map_pa, adt_pa, kernel_pa, bootptd_offset;
	unsigned int entries_checked, mapped_entries;
	int err;

	if (!region || !region->va || !region->handle ||
	    region->size != SZ_128M || !IS_ALIGNED(region->pa, SZ_2M) ||
	    !region->pa || region->pa >= SZ_4G || region->size > SZ_4G - region->pa)
		return -EINVAL;
	if (region->size < sizeof(*args) + map_bytes +
	    PREFLIGHT_UNVALIDATED_TREE_BYTES + ptd_bytes)
		return -ERANGE;

	owned_end = region->pa + region->size;
	map_pa = region->pa + sizeof(*args);
	adt_pa = map_pa + map_bytes;
	kernel_pa = region->pa + PREFLIGHT_KERNEL_OFFSET;
	bootptd_offset = region->size - ptd_bytes;
	if (adt_pa > owned_end ||
	    PREFLIGHT_UNVALIDATED_TREE_BYTES > owned_end - adt_pa ||
	    kernel_pa >= owned_end || PREFLIGHT_KERNEL_BYTES > owned_end - kernel_pa ||
	    bootptd_offset < PREFLIGHT_KERNEL_OFFSET + PREFLIGHT_KERNEL_BYTES)
		return -ERANGE;

	args = region->va;
	map = (void *)((unsigned char *)region->va + sizeof(*args));
	lease_ptd_fixture = (void *)((unsigned char *)region->va + bootptd_offset);
	core = (struct xnu_x86_boot_args_core) {
		.command_line = "",
		.memory_map_pa = map_pa,
		.memory_map_size = map_bytes,
		.memory_map_descriptor_size = sizeof(map[0]),
		.memory_map_descriptor_version = XNU_X86_EFI_DESCRIPTOR_VERSION,
		.device_tree_pa = adt_pa,
		/* Reserved address range only; this is not a constructed or valid ADT. */
		.device_tree_size = PREFLIGHT_UNVALIDATED_TREE_BYTES,
		.kernel_pa = kernel_pa,
		.kernel_size = PREFLIGHT_KERNEL_BYTES,
		.boot_mem_start = region->pa,
		.boot_mem_size = region->size,
		/* Synthetic fixture value; this is not the host's physical RAM size. */
		.physical_memory_size = region->size,
	};
	layout = (struct xnu_x86_boot_layout) {
		.carveout_pa = region->pa,
		.carveout_size = region->size,
		.boot_args_pa = region->pa,
		.bootstrap_bytes = PREFLIGHT_BOOTSTRAP_BYTES,
		.hib_bytes = PREFLIGHT_HIB_BYTES,
		/* Public xnu-12377.121.6 profile, not a Tahoe 26.7.3 claim. */
		.idle_kernel_pt_pages = PREFLIGHT_PUBLIC_XNU_NKPT,
	};

	err = xnu_x86_boot_args_build_core(args, &core);
	if (err)
		return err;
	err = xnu_x86_boot_layout_validate(args, &layout);
	if (err)
		return err;
	err = xnu_x86_boot_memory_map_build_owned(args, &layout, map, map_bytes);
	if (err)
		return err;
	err = xnu_x86_boot_args_validate(args);
	if (err)
		return err;
	err = xnu_x86_boot_memory_map_validate(args, map, map_bytes);
	if (err)
		return err;

	image_end = (xnu_boot_u64)args->kaddr + args->ksize;
	if (image_end > ~(xnu_boot_u64)0 - (SZ_4K - 1))
		return -ERANGE;
	first_usable = ALIGN(image_end, SZ_4K);
	if (layout.bootstrap_bytes > ~(xnu_boot_u64)0 - first_usable)
		return -ERANGE;
	first_usable += layout.bootstrap_bytes;
	err = xnu_x86_boot_memory_map_validate_owned(args, map, map_bytes,
						    region->pa, owned_end,
						    first_usable);
	if (err)
		return err;
	if (map[0].Type != 0 || map[0].PhysicalStart != region->pa ||
	    map[1].Type != 7 || map[1].PhysicalStart != first_usable)
		return -EIO;

	err = xnu_x86_boot_ptd_build(lease_ptd_fixture,
				     XNU_X86_BOOT_PTD_ENTRIES,
				     region->pa, region->size);
	if (err)
		return err;
	err = check_lease_ptd_fixture(lease_ptd_fixture, region->pa,
				      region->size, &entries_checked,
				      &mapped_entries);
	if (err)
		return err;
	if (mapped_entries != 64 ||
	    entries_checked != XNU_X86_BOOT_PTD_ENTRIES)
		return -EIO;

	pr_info("LIXNU_FKI_BOOT_METADATA_PREFLIGHT pass bootargs_layout_map_source=xnu-12377.121.6 bootargs_layout_map_commit=ac9718fb1af618d5ce8678d0dc6e8a58f252216f base=%#llx bytes=%#llx map_descriptors=2 lease_ptd_fixture=bounded mapped_entries=%u entries_checked=%u actual_bootptd=not_validated entry=not_attempted\n",
		(unsigned long long)region->pa,
		(unsigned long long)region->size,
		mapped_entries, entries_checked);
	return 0;
}

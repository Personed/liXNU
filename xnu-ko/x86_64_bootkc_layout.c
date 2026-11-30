// SPDX-License-Identifier: GPL-2.0-only
/* Shared pinned synthetic BootKC layout validation for kernel test consumers. */
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/sizes.h>
#include "x86_64_boot_memory_map.h"
#include "x86_64_bootkc_layout.h"
#include "x86_64_boot_layout.h"

#define XNU_X86_BOOTKC_BYTES SZ_128M
#define XNU_X86_BOOTKC_IMAGE_BYTES 0x4078000UL
#define XNU_X86_BOOTKC_IMAGE_OFFSET SZ_1M
#define XNU_X86_BOOTKC_ALIGN SZ_2M

int xnu_x86_bootkc_validate_layout(u64 base, u64 bytes)
{
	struct xnu_x86_boot_args *args;
	struct xnu_x86_efi_memory_range map[XNU_X86_OWNED_EFI_MAP_ENTRIES];
	const struct xnu_x86_boot_layout layout = {
		.carveout_pa = base, .carveout_size = bytes, .boot_args_pa = base,
		.bootstrap_bytes = 0x203000, .hib_bytes = SZ_1M,
		.idle_kernel_pt_pages = XNU_X86_BOOTKC_NKPT,
	};
	int err;

	if (bytes != XNU_X86_BOOTKC_BYTES || !base ||
	    !IS_ALIGNED(base, XNU_X86_BOOTKC_ALIGN) ||
	    base > U32_MAX - 2 * SZ_1M)
		return -EINVAL;
	args = kzalloc(sizeof(*args), GFP_KERNEL);
	if (!args)
		return -ENOMEM;
	args->Version = 2;
	args->Revision = 1;
	args->efiMode = 64;
	args->bootMemStart = base;
	args->bootMemSize = bytes;
	args->kaddr = base + XNU_X86_BOOTKC_IMAGE_OFFSET;
	args->ksize = XNU_X86_BOOTKC_IMAGE_BYTES;
	args->kslide = base;
	args->KC_hdrs_vaddr = base + 2 * SZ_1M;
	args->MemoryMap = base + SZ_4K;
	args->MemoryMapSize = sizeof(map);
	args->MemoryMapDescriptorSize = sizeof(map[0]);
	args->MemoryMapDescriptorVersion = XNU_X86_EFI_DESCRIPTOR_VERSION;
	args->deviceTreeP = base + 2 * SZ_4K;
	args->deviceTreeLength = 48;
	args->PhysicalMemorySize = bytes;
	/* Exercise the two-descriptor map contract without dereferencing MemoryMap. */
	err = xnu_x86_boot_memory_map_build_owned(args, &layout, map, sizeof(map));
	kfree(args);
	return err;
}

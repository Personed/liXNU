// SPDX-License-Identifier: APSL-2.0
#include "x86_64_boot_kc.h"
#include "x86_64_boot_ptd.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>

#define HIGH_ALIAS 0xffffff8000000000ULL
#define PAGE_BYTES 4096ULL
#define PAGE_ENTRIES 512U
#define LARGE_BYTES XNU_X86_BOOT_PTD_LEAF_BYTES
#define OWNED_PA 0x02000000ULL
#define OWNED_BYTES 0x05000000ULL
#define IMAGE_PA (OWNED_PA + 0x100000ULL)
#define IMAGE_BYTES 0x04300000ULL
#define TABLE_PA (OWNED_PA + 0x10000ULL)

/* Synthetic outer header placement. Inner and fixup offsets come from #222. */
#define OUTER_TEXT_VA (HIGH_ALIAS + 0x00200000ULL)
#define OUTER_PA (OWNED_PA + 0x00200000ULL)
#define FIXUPS_PA (OWNED_PA + 0x0416b928ULL)
#define FLAT_COPY_PA (OUTER_PA + 0x0406b928ULL)

static xnu_boot_u64 tables[6 * PAGE_ENTRIES];

static const struct xnu_x86_boot_layout layout = {
	.carveout_pa = OWNED_PA,
	.carveout_size = OWNED_BYTES,
	.boot_args_pa = OWNED_PA,
	.bootstrap_bytes = 0x210000,
	.hib_bytes = 0xb0000,
	.idle_kernel_pt_pages = 500,
};

static const struct xnu_x86_page_table_snapshot snapshot = {
	.entries = tables,
	.size = sizeof(tables),
	.pa = TABLE_PA,
	.root_pa = TABLE_PA,
	.physical_bits = 46,
};

static const struct xnu_macho_x86_64_info observed_layout = {
	.inspection_flags = XNU_MACHO_X86_64_IS_FILESET |
			    XNU_MACHO_X86_64_HAS_KERNEL_ENTRY |
			    XNU_MACHO_X86_64_KERNEL_FIRST_CMD_SEGMENT,
	.load_command_bytes = 0x4000,
	.kernel_entry_sizeofcmds = 4904,
	.kernel_entry_segment_count = 14,
	.kernel_entry_vmaddr = HIGH_ALIAS + 0x002e8000,
	.kernel_entry_fileoff = 0xe8000,
	.segments[0] = {
		.vmaddr = HIGH_ALIAS + 0x002e8000,
		.vmsize = 0xa00000,
		.fileoff = 0xe8000,
		.filesize = 0x9ff128,
	},
	.fileset_fixups = {
		.linkedit_vmaddr = HIGH_ALIAS + 0x03404000,
		.linkedit_vmsize = 0xd74000,
		.linkedit_fileoff = 0x3304000,
		.linkedit_filesize = 0xd74000,
		.dataoff = 0x406b928,
		.datasize = 0x8caa,
	},
};

int main(void)
{
	const struct xnu_x86_boot_args_core core = {
		.command_line = "",
		.memory_map_pa = OWNED_PA + PAGE_BYTES,
		.memory_map_size = sizeof(struct xnu_x86_efi_memory_range),
		.memory_map_descriptor_size = sizeof(struct xnu_x86_efi_memory_range),
		.memory_map_descriptor_version = 1,
		.device_tree_pa = OWNED_PA + 2 * PAGE_BYTES,
		.device_tree_size = 48,
		.kernel_pa = IMAGE_PA,
		.kernel_size = IMAGE_BYTES,
		.physical_memory_size = OWNED_BYTES,
	};
	struct xnu_macho_x86_64_info changed;
	struct xnu_x86_boot_args args;
	xnu_boot_u64 *ptd = tables + 2 * PAGE_ENTRIES;
	xnu_boot_u64 leaf;
	unsigned int i;

	tables[0] = (TABLE_PA + PAGE_BYTES) | 3;
	tables[511] = tables[0];
	for (i = 0; i < 4; i++)
		tables[PAGE_ENTRIES + i] = (TABLE_PA + (2 + i) * PAGE_BYTES) | 3;
	assert(xnu_x86_boot_ptd_build(ptd, XNU_X86_BOOT_PTD_ENTRIES,
				     OWNED_PA, OWNED_BYTES) == 0);
	assert(xnu_x86_page_table_audit(&snapshot, OWNED_PA, OWNED_BYTES) == 0);
	assert(xnu_x86_boot_args_build_core(&args, &core) == 0);

	args.kslide = OWNED_PA;
	args.KC_hdrs_vaddr = OUTER_PA;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == -EOPNOTSUPP);
	args.Revision = 1;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == 0);
	args.KC_hdrs_vaddr = 0;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == -ERANGE);
	args.KC_hdrs_vaddr = OUTER_PA + PAGE_BYTES;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == -ERANGE);
	args.KC_hdrs_vaddr = OUTER_PA;
	args.kslide = OWNED_PA + PAGE_BYTES;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == -ERANGE);
	args.kslide = OWNED_PA;

	changed = observed_layout;
	changed.inspection_flags &= ~XNU_MACHO_X86_64_KERNEL_FIRST_CMD_SEGMENT;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&changed, OUTER_TEXT_VA) == -EOPNOTSUPP);
	changed = observed_layout;
	changed.kernel_entry_vmaddr += PAGE_BYTES;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&changed, OUTER_TEXT_VA) == -ENOEXEC);
	changed = observed_layout;
	changed.fileset_fixups.linkedit_filesize = 0x1000;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&changed, OUTER_TEXT_VA) == -ENOEXEC);
	changed = observed_layout;
	changed.kernel_entry_fixups.datasize = 0x100;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&changed, OUTER_TEXT_VA) == -EOPNOTSUPP);

	leaf = ptd[OUTER_PA / LARGE_BYTES];
	ptd[OUTER_PA / LARGE_BYTES] &= ~2ULL;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == -EPERM);
	ptd[OUTER_PA / LARGE_BYTES] = leaf;

	/* The flat-copy guess resolves independently but the real alias is absent. */
	assert(FIXUPS_PA / LARGE_BYTES != FLAT_COPY_PA / LARGE_BYTES);
	assert(ptd[FLAT_COPY_PA / LARGE_BYTES] & 1ULL);
	ptd[FIXUPS_PA / LARGE_BYTES] = 0;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == -ENOENT);
	puts("xnu x86 fileset bootstrap placement fixture passed");
	return 0;
}

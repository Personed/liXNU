// SPDX-License-Identifier: APSL-2.0
#include "x86_64_boot_kc.h"
#include "x86_64_boot_ptd.h"
#include "x86_64_pte_placement.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
#define OUTER_TEXT_BYTES 4096ULL
#define OUTER_PA (OWNED_PA + 0x00200000ULL)
#define HIB_VA (HIGH_ALIAS + 0x00100000ULL)
#define HIB_FILEOFF 0x1000ULL
#define HIB_BYTES 4096ULL
#define PRELINK_INFO_VA (HIGH_ALIAS + 0x00cfc000ULL)
#define PRELINK_INFO_FILEOFF 0x00afc000ULL
#define PRELINK_INFO_BYTES 4096ULL
#define DATA_VMSIZE 0xa00000ULL
#define DATA_FILESIZE 0x9ff128ULL
#define FIXUPS_PA (OWNED_PA + 0x0416b928ULL)
#define FLAT_COPY_PA (OUTER_PA + 0x0406b928ULL)

#define FILESET_BYTES 0x04078000U
#define KERNEL_VA (HIGH_ALIAS + 0x002e8000ULL)
#define KERNEL_FILEOFF 0x000e8000U
#define LINKEDIT_VA (HIGH_ALIAS + 0x03404000ULL)
#define LINKEDIT_FILEOFF 0x03304000U
#define LINKEDIT_BYTES 0x00d74000U
#define FIXUPS_FILEOFF 0x0406b928U
#define FIXUPS_BYTES 0x00008caaU
#define FIXUPS_STARTS_OFFSET 28U
#define FIXUPS_IMPORTS_OFFSET 76U
#define OUTER_HIB_INDEX 3U
#define OUTER_LINKEDIT_INDEX 4U
#define FIXUPS_CHAIN_RECORD_OFFSET 24U
#define FIXUPS_CHAIN_WORD_OFFSET 16U
#define LOCAL_RELOC_FILEOFF (LINKEDIT_FILEOFF + 0x100U)
#define LOCAL_HIB_RELOC_COUNT 14U
#define LOCAL_RELOC_COUNT (LOCAL_HIB_RELOC_COUNT + 1U)
#define MACH_HEADER_BYTES 32U
#define SEGMENT_COMMAND_BYTES 72U
#define FILESET_ENTRY_BYTES 56U
#define FIXUPS_COMMAND_BYTES 16U
#define DYSYMTAB_COMMAND_BYTES 80U
#define THREAD_COMMAND_BYTES 184U
#define KERNEL_COMMAND_BYTES 4904U
#define OTHER_COMMAND_BYTES (KERNEL_COMMAND_BYTES - SEGMENT_COMMAND_BYTES)

static xnu_boot_u64 tables[7 * PAGE_ENTRIES];
/* Only the command pages are populated. The large extents mirror #222. */
static unsigned char collection[FILESET_BYTES];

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

static void put_u16(unsigned char *out, xnu_boot_u16 value)
{
	out[0] = value;
	out[1] = value >> 8;
}

static void put_u32(unsigned char *out, xnu_boot_u32 value)
{
	unsigned int i;

	for (i = 0; i < 4; i++)
		out[i] = value >> (i * 8U);
}

static xnu_boot_u32 get_u32(const unsigned char *in)
{
	return (xnu_boot_u32)in[0] | (xnu_boot_u32)in[1] << 8 |
	       (xnu_boot_u32)in[2] << 16 | (xnu_boot_u32)in[3] << 24;
}

static xnu_boot_u64 get_u64(const unsigned char *in)
{
	return (xnu_boot_u64)get_u32(in) | (xnu_boot_u64)get_u32(in + 4U) << 32;
}

static void put_u64(unsigned char *out, xnu_boot_u64 value)
{
	put_u32(out, (xnu_boot_u32)value);
	put_u32(out + 4, value >> 32);
}

static void put_header(unsigned char *out, xnu_boot_u32 file_type,
		       xnu_boot_u32 command_count, xnu_boot_u32 command_bytes)
{
	put_u32(out, 0xfeedfacf);
	put_u32(out + 4, 0x01000007); /* CPU_TYPE_X86_64 */
	put_u32(out + 8, 3); /* CPU_SUBTYPE_X86_64_ALL */
	put_u32(out + 12, file_type);
	put_u32(out + 16, command_count);
	put_u32(out + 20, command_bytes);
}

static void put_segment(unsigned char *out, const char *name, xnu_boot_u64 va,
			xnu_boot_u64 vm_bytes, xnu_boot_u64 fileoff, xnu_boot_u64 bytes)
{
	put_u32(out, 0x19); /* LC_SEGMENT_64 */
	put_u32(out + 4, SEGMENT_COMMAND_BYTES);
	memcpy(out + 8, name, strlen(name));
	put_u64(out + 24, va);
	put_u64(out + 32, vm_bytes);
	put_u64(out + 40, fileoff);
	put_u64(out + 48, bytes);
}

static void make_outer_commands(void)
{
	unsigned char *entry = collection + MACH_HEADER_BYTES;
	unsigned char *text = entry + FILESET_ENTRY_BYTES;
	unsigned char *prelink_info = text + SEGMENT_COMMAND_BYTES;
	unsigned char *data = prelink_info + SEGMENT_COMMAND_BYTES;
	unsigned char *hib = data + SEGMENT_COMMAND_BYTES;
	unsigned char *linkedit = hib + SEGMENT_COMMAND_BYTES;
	unsigned char *dysymtab = linkedit + SEGMENT_COMMAND_BYTES;
	unsigned char *fixups = dysymtab + DYSYMTAB_COMMAND_BYTES;
	unsigned char *thread = fixups + FIXUPS_COMMAND_BYTES;

	put_header(collection, 12, 9, FILESET_ENTRY_BYTES +
		   5 * SEGMENT_COMMAND_BYTES + DYSYMTAB_COMMAND_BYTES +
		   FIXUPS_COMMAND_BYTES + THREAD_COMMAND_BYTES);
	put_u32(entry, 0x80000035); /* LC_FILESET_ENTRY */
	put_u32(entry + 4, FILESET_ENTRY_BYTES);
	put_u64(entry + 8, KERNEL_VA);
	put_u64(entry + 16, KERNEL_FILEOFF);
	put_u32(entry + 24, 32);
	memcpy(entry + 32, "com.apple.kernel", sizeof("com.apple.kernel"));
	put_segment(text, "__TEXT", OUTER_TEXT_VA, OUTER_TEXT_BYTES, 0, OUTER_TEXT_BYTES);
	/* Tahoe's first writable outer segment is __PRELINK_INFO. The later
	 * __HIB is writable too, but must not become the relocation base. */
	put_segment(prelink_info, "__PRELINK_INFO", PRELINK_INFO_VA,
		    PRELINK_INFO_BYTES, PRELINK_INFO_FILEOFF, PRELINK_INFO_BYTES);
	put_u32(prelink_info + 56, 3);
	put_u32(prelink_info + 60, 3);
	put_segment(data, "__DATA", KERNEL_VA, DATA_VMSIZE, KERNEL_FILEOFF, DATA_FILESIZE);
	put_u32(data + 56, 7);
	put_u32(data + 60, 7);
	put_segment(hib, "__HIB", HIB_VA, HIB_BYTES, HIB_FILEOFF, HIB_BYTES);
	put_u32(hib + 56, 7);
	put_u32(hib + 60, 7);
	put_segment(linkedit, "__LINKEDIT", LINKEDIT_VA, LINKEDIT_BYTES,
		    LINKEDIT_FILEOFF, LINKEDIT_BYTES);
	put_u32(dysymtab, 0xb); /* LC_DYSYMTAB */
	put_u32(dysymtab + 4, DYSYMTAB_COMMAND_BYTES);
	put_u32(dysymtab + 72, LOCAL_RELOC_FILEOFF);
	put_u32(dysymtab + 76, LOCAL_RELOC_COUNT);
	put_u32(fixups, 0x80000034); /* LC_DYLD_CHAINED_FIXUPS */
	put_u32(fixups + 4, FIXUPS_COMMAND_BYTES);
	put_u32(fixups + 8, FIXUPS_FILEOFF);
	put_u32(fixups + 12, FIXUPS_BYTES);
	put_u32(collection + FIXUPS_FILEOFF, 0); /* dyld_chained_fixups_header */
	put_u32(collection + FIXUPS_FILEOFF + 4, FIXUPS_STARTS_OFFSET);
	put_u32(collection + FIXUPS_FILEOFF + 8, FIXUPS_IMPORTS_OFFSET);
	put_u32(collection + FIXUPS_FILEOFF + 12, FIXUPS_IMPORTS_OFFSET);
	put_u32(collection + FIXUPS_FILEOFF + 16, 0); /* imports_count */
	put_u32(collection + FIXUPS_FILEOFF + 20, 1); /* imports_format */
	put_u32(collection + FIXUPS_FILEOFF + 24, 0); /* symbols_format */
	put_u32(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET, 5);
	put_u32(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET + 4, 0);
	put_u32(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET + 8, 0);
	put_u32(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET + 12, 0);
	put_u32(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET + 4 * (OUTER_HIB_INDEX + 1),
		FIXUPS_CHAIN_RECORD_OFFSET);
	put_u32(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET + 20, 0);
	put_u32(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET +
		FIXUPS_CHAIN_RECORD_OFFSET, 24);
	put_u16(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET +
		FIXUPS_CHAIN_RECORD_OFFSET + 4, PAGE_BYTES);
	put_u16(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET +
		FIXUPS_CHAIN_RECORD_OFFSET + 6, 11);
	put_u64(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET +
		FIXUPS_CHAIN_RECORD_OFFSET + 8, HIB_VA - OUTER_TEXT_VA);
	put_u32(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET +
		FIXUPS_CHAIN_RECORD_OFFSET + 16, 0);
	put_u16(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET +
		FIXUPS_CHAIN_RECORD_OFFSET + 20, 1);
	put_u16(collection + FIXUPS_FILEOFF + FIXUPS_STARTS_OFFSET +
		FIXUPS_CHAIN_RECORD_OFFSET + 22, FIXUPS_CHAIN_WORD_OFFSET);
	/* Format 11's next field is a byte distance, so visit both words. */
	put_u64(collection + HIB_FILEOFF + FIXUPS_CHAIN_WORD_OFFSET,
		(xnu_boot_u64)8U << 51);
	put_u64(collection + HIB_FILEOFF + FIXUPS_CHAIN_WORD_OFFSET + 8U, 0);
	put_u32(thread, 5); /* LC_UNIXTHREAD */
	put_u32(thread + 4, THREAD_COMMAND_BYTES);
	put_u32(thread + 8, 4); /* x86_THREAD_STATE64 */
	put_u32(thread + 12, 42);
	put_u64(thread + 16 + 16 * 8, HIB_VA);
	for (unsigned int i = 0; i < LOCAL_HIB_RELOC_COUNT; i++) {
		put_u32(collection + LOCAL_RELOC_FILEOFF + i * 8U,
			(xnu_boot_u32)(HIB_VA + 0x100U + i * 8U - PRELINK_INFO_VA));
		put_u32(collection + LOCAL_RELOC_FILEOFF + i * 8U + 4U, 2U << 25);
		put_u32(collection + HIB_FILEOFF + 0x100U + i * 8U,
			0x00101040U + i * 0x100U);
	}
	put_u32(collection + LOCAL_RELOC_FILEOFF + LOCAL_HIB_RELOC_COUNT * 8U,
		(xnu_boot_u32)(KERNEL_VA + 0x2000U - PRELINK_INFO_VA));
	put_u32(collection + LOCAL_RELOC_FILEOFF + LOCAL_HIB_RELOC_COUNT * 8U + 4U,
		3U << 25);
	put_u64(collection + KERNEL_FILEOFF + 0x2000U,
		HIGH_ALIAS + 0x00101040ULL);
	collection[OUTER_TEXT_BYTES - 1] = 0x31;
	collection[HIB_FILEOFF + HIB_BYTES - 1] = 0x32;
	collection[KERNEL_FILEOFF + DATA_FILESIZE - 1] = 0x33;
	collection[PRELINK_INFO_FILEOFF + PRELINK_INFO_BYTES - 1] = 0x35;
	collection[LINKEDIT_FILEOFF + LINKEDIT_BYTES - 1] = 0x34;
}

static void make_kernel_commands(int segment_first)
{
	unsigned char *header = collection + KERNEL_FILEOFF;
	unsigned char *commands = header + MACH_HEADER_BYTES;
	unsigned char *segment = commands;
	unsigned char *other = commands + SEGMENT_COMMAND_BYTES;

	put_header(header, 2, 2, KERNEL_COMMAND_BYTES);
	memset(commands, 0, KERNEL_COMMAND_BYTES);
	if (!segment_first) {
		other = commands;
		segment = commands + OTHER_COMMAND_BYTES;
	}
	put_u32(other, 0x1234); /* Unrecognized but bounded optional command. */
	put_u32(other + 4, OTHER_COMMAND_BYTES);
	put_segment(segment, "__TEXT", KERNEL_VA, 0xa00000, KERNEL_FILEOFF, 0x9ff128);
}

static const struct xnu_macho_x86_64_segment *find_segment(
	const struct xnu_macho_x86_64_segment *segments, unsigned int count,
	const char *name)
{
	unsigned int i;

	for (i = 0; i < count; i++) {
		if (!strncmp((const char *)segments[i].name, name, sizeof(segments[i].name)))
			return &segments[i];
	}
	return NULL;
}

int main(int argc, char **argv)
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
		.boot_mem_start = OWNED_PA,
		.boot_mem_size = OWNED_BYTES,
		.physical_memory_size = OWNED_BYTES,
	};
	struct xnu_macho_x86_64_info observed_layout, changed;
	struct xnu_macho_x86_64_segment outer[8] = { 0 }, changed_outer[8] = { 0 };
	unsigned int outer_count = 0;
	struct xnu_x86_boot_args args, prepared, expected, zero = { 0 };
	union { struct xnu_x86_boot_args aligned; unsigned char bytes[sizeof(args) + 8]; } overlap;
	unsigned char expected_fixup_bytes[16];
	xnu_boot_u64 *ptd = tables + 2 * PAGE_ENTRIES;
	xnu_boot_u64 *pt = tables + 6 * PAGE_ENTRIES;
	unsigned int kernel_page = (KERNEL_VA - OUTER_TEXT_VA) / PAGE_BYTES;
	xnu_boot_u64 leaf, wanted_slide = OWNED_PA, wanted_header = OUTER_PA;
	int prepare_err;
	unsigned int i;
	const xnu_boot_u64 kernel_data_pa = OWNED_PA + (KERNEL_VA - HIGH_ALIAS);
	struct xnu_x86_pte_object_span placement_objects[] = {
		{ { OUTER_PA, OUTER_TEXT_BYTES }, XNU_X86_PTE_OBJECT_COPY },
		{ { kernel_data_pa, DATA_FILESIZE }, XNU_X86_PTE_OBJECT_COPY },
		{ { kernel_data_pa + DATA_FILESIZE, DATA_VMSIZE - DATA_FILESIZE },
		  XNU_X86_PTE_OBJECT_ZERO_FILL },
		{ { FIXUPS_PA, FIXUPS_BYTES }, XNU_X86_PTE_OBJECT_COPY },
		{ { IMAGE_PA + IMAGE_BYTES, 0x210000 },
		  XNU_X86_PTE_OBJECT_BOOTSTRAP_ALLOC },
		{ { IMAGE_PA, IMAGE_BYTES }, XNU_X86_PTE_OBJECT_BOOTKC_IMAGE },
		{ { OWNED_PA, PAGE_BYTES }, XNU_X86_PTE_OBJECT_BOOT_ARGS },
		{ { OWNED_PA + PAGE_BYTES, sizeof(struct xnu_x86_efi_memory_range) },
		  XNU_X86_PTE_OBJECT_MEMORY_MAP },
		{ { OWNED_PA + 2 * PAGE_BYTES, 48 }, XNU_X86_PTE_OBJECT_DEVICE_TREE },
	};
	const struct xnu_x86_pte_placement_input placement = {
		.owned = { OWNED_PA, OWNED_BYTES },
		.early_table_region = { TABLE_PA, sizeof(tables) },
		.table_image = { TABLE_PA, sizeof(tables) },
		.root_pa = TABLE_PA,
		.objects = placement_objects,
		.object_count = sizeof(placement_objects) / sizeof(placement_objects[0]),
	};

	assert(xnu_x86_pte_validate_table_placement(&placement) == 0);
	tables[0] = (TABLE_PA + PAGE_BYTES) | 3;
	tables[511] = tables[0];
	for (i = 0; i < 4; i++)
		tables[PAGE_ENTRIES + i] = (TABLE_PA + (2 + i) * PAGE_BYTES) | 3;
	assert(xnu_x86_boot_ptd_build(ptd, XNU_X86_BOOT_PTD_ENTRIES,
				     OWNED_PA, OWNED_BYTES) == 0);
	assert(xnu_x86_page_table_audit(&snapshot, OWNED_PA, OWNED_BYTES) == 0);
	assert(xnu_x86_boot_args_build_core(&args, &core) == 0);
	make_outer_commands();
	make_kernel_commands(1);
	memcpy(expected_fixup_bytes, collection + FIXUPS_FILEOFF,
	       sizeof(expected_fixup_bytes));
	assert(xnu_macho_x86_64_parse(collection, sizeof(collection), &observed_layout) == 0);
	assert(observed_layout.fileset_local_relocs.command_present == 1);
	assert(observed_layout.fileset_local_relocs.dataoff == LOCAL_RELOC_FILEOFF);
	assert(observed_layout.fileset_local_relocs.count == LOCAL_RELOC_COUNT);
	assert(xnu_macho_x86_64_inspect_outer_segments(collection, sizeof(collection),
						       outer, 8, &outer_count) == 0);

	/* Revision 1 is published only after the supplied mappings validate. */
	memset(&prepared, 0xa5, sizeof(prepared));
	assert(xnu_x86_boot_kc_prepare(&prepared, &args, OUTER_PA, OWNED_PA,
				       &layout, &snapshot, &observed_layout,
				       OUTER_TEXT_VA) == 0);
	assert(args.Revision == 0 && args.KC_hdrs_vaddr == 0);
	assert(prepared.Revision == 1 && prepared.KC_hdrs_vaddr == OUTER_PA &&
	       prepared.kslide == OWNED_PA);
	expected = args;
	expected.Revision = 1;
	expected.KC_hdrs_vaddr = OUTER_PA;
	expected.kslide = OWNED_PA;
	assert(memcmp(&prepared, &expected, sizeof(prepared)) == 0);
	assert(xnu_x86_boot_kc_prepare(&args, &args, OUTER_PA, OWNED_PA,
				       &layout, &snapshot, &observed_layout,
				       OUTER_TEXT_VA) == -EINVAL);
	memcpy(&overlap.aligned, &args, sizeof(args));
	assert(xnu_x86_boot_kc_prepare((struct xnu_x86_boot_args *)(void *)(overlap.bytes + 8),
				       &overlap.aligned, OUTER_PA, OWNED_PA, &layout,
				       &snapshot, &observed_layout, OUTER_TEXT_VA) == -EINVAL);
	assert(memcmp(&overlap.aligned, &args, sizeof(args)) == 0);
	memset(&prepared, 0xa5, sizeof(prepared));
	assert(xnu_x86_boot_kc_prepare(&prepared, &args, OUTER_PA + PAGE_BYTES,
				       OWNED_PA, &layout, &snapshot, &observed_layout,
				       OUTER_TEXT_VA) == -ERANGE);
	assert(memcmp(&prepared, &zero, sizeof(prepared)) == 0);
	memset(&prepared, 0xa5, sizeof(prepared));
	assert(xnu_x86_boot_kc_prepare(&prepared, &args, OUTER_PA, 1ULL << 32,
				       &layout, &snapshot, &observed_layout,
				       OUTER_TEXT_VA) == -ERANGE);
	assert(prepared.Version == 0xa5a5);
	args.arvRootHashStart = 1;
	assert(xnu_x86_boot_kc_prepare(&prepared, &args, OUTER_PA, OWNED_PA,
				       &layout, &snapshot, &observed_layout,
				       OUTER_TEXT_VA) == -EOPNOTSUPP);
	args.arvRootHashStart = 0;

	if (argc == 3 && !strcmp(argv[1], "--check-primary-target")) {
		xnu_boot_u64 word = strtoull(argv[2], NULL, 0);
		int result;

		result = xnu_x86_boot_kc_prepare(&prepared, &args, OUTER_PA, OWNED_PA,
						&layout, &snapshot, &observed_layout, OUTER_TEXT_VA);
		if (!result)
			result = xnu_x86_boot_kc_validate_primary_target(&prepared, &layout, &snapshot,
									   outer, outer_count, sizeof(collection),
									   word, 1, 0);
		printf("primary_target_result=%d\n", result);
		return result ? 1 : 0;
	}

	if (argc == 3 && !strcmp(argv[1], "--dump-collection")) {
		FILE *out = fopen(argv[2], "wb");

		if (!out)
			return 2;
		{
			int bad = fwrite(collection, 1, sizeof(collection), out) != sizeof(collection);

			if (fclose(out))
				bad = 1;
			return bad ? 2 : 0;
		}
	}

	if (argc == 2 && !strcmp(argv[1], "--metadata")) {
		struct xnu_macho_x86_64_segment outer[XNU_MACHO_X86_64_MAX_SEGMENTS];
		const struct xnu_macho_x86_64_segment *text, *prelink_info, *hib;
		const struct xnu_macho_x86_64_segment *data, *linkedit;
		unsigned int count = 0;

		assert(xnu_macho_x86_64_inspect_outer_segments(collection, sizeof(collection),
							       outer, XNU_MACHO_X86_64_MAX_SEGMENTS,
							       &count) == 0);
		text = find_segment(outer, count, "__TEXT");
		prelink_info = find_segment(outer, count, "__PRELINK_INFO");
		hib = find_segment(outer, count, "__HIB");
		data = find_segment(outer, count, "__DATA");
		linkedit = find_segment(outer, count, "__LINKEDIT");
		assert(text && prelink_info && hib && data && linkedit);
		printf("fileset_bytes=%llx\n", (unsigned long long)sizeof(collection));
		printf("load_command_bytes=%x\n", observed_layout.load_command_bytes);
		printf("text_unslid=%llx\n", (unsigned long long)(text->vmaddr - HIGH_ALIAS));
		printf("text_fileoff=%llx\n", (unsigned long long)text->fileoff);
		printf("text_bytes=%llx\n", (unsigned long long)text->filesize);
		printf("text_vmsize=%llx\n", (unsigned long long)text->vmsize);
		printf("prelink_info_unslid=%llx\n",
		       (unsigned long long)(prelink_info->vmaddr - HIGH_ALIAS));
		printf("prelink_info_fileoff=%llx\n",
		       (unsigned long long)prelink_info->fileoff);
		printf("prelink_info_bytes=%llx\n",
		       (unsigned long long)prelink_info->filesize);
		printf("prelink_info_vmsize=%llx\n",
		       (unsigned long long)prelink_info->vmsize);
		printf("hib_unslid=%llx\n", (unsigned long long)(hib->vmaddr - HIGH_ALIAS));
		printf("hib_fileoff=%llx\n", (unsigned long long)hib->fileoff);
		printf("hib_bytes=%llx\n", (unsigned long long)hib->filesize);
		printf("hib_vmsize=%llx\n", (unsigned long long)hib->vmsize);
		printf("data_unslid=%llx\n", (unsigned long long)(data->vmaddr - HIGH_ALIAS));
		printf("data_fileoff=%llx\n", (unsigned long long)data->fileoff);
		printf("data_vmsize=%llx\n", (unsigned long long)data->vmsize);
		printf("data_filesize=%llx\n", (unsigned long long)data->filesize);
		printf("linkedit_unslid=%llx\n", (unsigned long long)(linkedit->vmaddr - HIGH_ALIAS));
		printf("linkedit_fileoff=%llx\n", (unsigned long long)linkedit->fileoff);
		printf("linkedit_bytes=%llx\n", (unsigned long long)linkedit->filesize);
		printf("linkedit_vmsize=%llx\n", (unsigned long long)linkedit->vmsize);
		printf("fixups_fileoff=%x\n", observed_layout.fileset_fixups.dataoff);
		printf("fixups_bytes=%x\n", observed_layout.fileset_fixups.datasize);
		return 0;
	}

	if (argc == 5 || argc == 8) {
		wanted_slide = strtoull(argv[1], NULL, 0);
		wanted_header = strtoull(argv[2], NULL, 0);
		args.kaddr = strtoull(argv[3], NULL, 0);
		args.ksize = strtoull(argv[4], NULL, 0);
	} else if (argc != 1) {
		return 2;
	}
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == -EOPNOTSUPP);
	prepare_err = xnu_x86_boot_kc_prepare(&prepared, &args, wanted_header,
					     wanted_slide, &layout, &snapshot,
					     &observed_layout, OUTER_TEXT_VA);
	if (argc == 5 || argc == 8)
		printf("revision1_prepare_result=%d\n", prepare_err);
	if (prepare_err && (argc == 5 || argc == 8)) {
		printf("preflight_result=%d\n", prepare_err);
		return prepare_err == -ERANGE ? 34 : 1;
	}
	assert(prepare_err == 0);
	args = prepared;
	if (argc == 1) {
		unsigned char *image = calloc(1, args.ksize);
		struct xnu_macho_x86_64_segment scratch[8];
		xnu_boot_u64 hib_offset, zero_offset, fixup_offset;
		xnu_boot_u64 kernel_target_offset = KERNEL_VA - HIB_VA + 0x2000U;

		assert(image);
		for (i = 0; i < outer_count; i++) {
			xnu_boot_u64 pa = outer[i].vmaddr - HIGH_ALIAS + args.kslide;

			assert(pa >= args.kaddr && outer[i].vmsize <= args.ksize - (pa - args.kaddr));
			memcpy(image + (pa - args.kaddr), collection + outer[i].fileoff,
			       outer[i].filesize);
		}
		hib_offset = HIB_VA - HIGH_ALIAS + args.kslide - args.kaddr;
		zero_offset = KERNEL_VA - HIGH_ALIAS + args.kslide - args.kaddr + DATA_FILESIZE;
		fixup_offset = FIXUPS_PA - args.kaddr;
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 8) == 0);
		{
			struct xnu_x86_boot_kc_local_reloc_audit audit;
			struct xnu_x86_boot_kc_local_reloc_target target_scratch[
				LOCAL_RELOC_COUNT];
			struct xnu_x86_boot_kc_local_reloc_audit apply_audit;
			unsigned char *apply_image = malloc(args.ksize);
			unsigned char saved_collection_header[MACH_HEADER_BYTES];
			unsigned char *first_record = collection + LOCAL_RELOC_FILEOFF;
			unsigned char *last_record = collection + LOCAL_RELOC_FILEOFF +
				LOCAL_HIB_RELOC_COUNT * 8U;
			unsigned char *dysymtab = collection + MACH_HEADER_BYTES +
				FILESET_ENTRY_BYTES + 5 * SEGMENT_COMMAND_BYTES;
			unsigned char *chain_record = collection + FIXUPS_FILEOFF +
				FIXUPS_STARTS_OFFSET + FIXUPS_CHAIN_RECORD_OFFSET;
			xnu_boot_u32 saved_address = get_u32(first_record);
			xnu_boot_u32 saved_last_address = get_u32(last_record);
			xnu_boot_u32 saved_bits = get_u32(first_record + 4);
			xnu_boot_u32 saved_external = get_u32(dysymtab + 68);
			xnu_boot_u32 saved_offset = get_u32(dysymtab + 72);
			xnu_boot_u16 saved_pointer_format =
				(xnu_boot_u16)(chain_record[6] | (chain_record[7] << 8));
			unsigned char saved_targets[12];

			assert(apply_image);
			memcpy(apply_image, image, args.ksize);
			{
				xnu_boot_u32 original32 = get_u32(image + hib_offset + 0x100U);
				xnu_boot_u64 original64 = get_u64(image + kernel_target_offset);

				assert(xnu_x86_boot_kc_apply_local_relocations(
					       &args, &observed_layout, outer, 8,
					       collection, sizeof(collection), apply_image, args.ksize,
					       target_scratch, LOCAL_RELOC_COUNT, &apply_audit) == 0);
				assert(apply_audit.relocation_count == LOCAL_RELOC_COUNT &&
				       apply_audit.width32_count == LOCAL_HIB_RELOC_COUNT &&
				       apply_audit.width64_count == 1U);
				for (i = 0; i < LOCAL_HIB_RELOC_COUNT; i++) {
					unsigned long target = hib_offset + 0x100U + i * 8U;
					xnu_boot_u32 original = get_u32(image + target);

					assert(get_u32(apply_image + target) ==
					       original + (xnu_boot_u32)args.kslide);
				}
				assert(get_u32(apply_image + hib_offset + 0x100U) ==
				       original32 + (xnu_boot_u32)args.kslide);
				assert(get_u64(apply_image + kernel_target_offset) ==
				       original64 + args.kslide);
				assert(get_u32(image + hib_offset + 0x100U) == original32);
				assert(get_u64(image + kernel_target_offset) == original64);

				/* Output scratch must not alias bytes the API is about to
				 * inspect or publish. */
				memcpy(saved_collection_header, collection,
				       sizeof(saved_collection_header));
				assert(xnu_x86_boot_kc_apply_local_relocations(
					       &args, &observed_layout,
					       (struct xnu_macho_x86_64_segment *)(void *)collection,
					       8, collection, sizeof(collection), image, args.ksize,
					       target_scratch, LOCAL_RELOC_COUNT, &apply_audit) == -EINVAL);
				assert(memcmp(saved_collection_header, collection,
					      sizeof(saved_collection_header)) == 0);
				assert(xnu_x86_boot_kc_apply_local_relocations(
					       &args, &observed_layout, outer, 8,
					       collection, sizeof(collection), image, args.ksize,
					       target_scratch, LOCAL_RELOC_COUNT,
					       (struct xnu_x86_boot_kc_local_reloc_audit *)(void *)collection) == -EINVAL);
				assert(memcmp(saved_collection_header, collection,
					      sizeof(saved_collection_header)) == 0);
				assert(xnu_x86_boot_kc_apply_local_relocations(
					       &args,
					       (struct xnu_macho_x86_64_info *)(void *)collection,
					       outer, 8, collection, sizeof(collection), image,
					       args.ksize, target_scratch, LOCAL_RELOC_COUNT,
					       &apply_audit) == -EINVAL);
				assert(memcmp(saved_collection_header, collection,
					      sizeof(saved_collection_header)) == 0);

				/* A late 64-bit overflow must not leave the earlier 32-bit
				 * records partially applied. */
				put_u64(collection + KERNEL_FILEOFF + 0x2000U, ~(xnu_boot_u64)0);
				put_u64(image + kernel_target_offset, ~(xnu_boot_u64)0);
				memcpy(apply_image, image, args.ksize);
				memset(&apply_audit, 0xa5, sizeof(apply_audit));
				assert(xnu_x86_boot_kc_apply_local_relocations(
					       &args, &observed_layout, outer, 8,
					       collection, sizeof(collection), apply_image, args.ksize,
					       target_scratch, LOCAL_RELOC_COUNT, &apply_audit) == -ERANGE);
				assert(get_u32(apply_image + hib_offset + 0x100U) == original32);
				assert(get_u64(apply_image + kernel_target_offset) ==
				       ~(xnu_boot_u64)0);
				assert(apply_audit.relocation_count == 0xa5a5a5a5U);
				put_u64(collection + KERNEL_FILEOFF + 0x2000U, original64);
				put_u64(image + kernel_target_offset, original64);

				/* A 32-bit target cannot wrap when the slide is added. */
				put_u32(collection + HIB_FILEOFF + 0x100U, 0xffffffffU);
				put_u32(image + hib_offset + 0x100U, 0xffffffffU);
				memcpy(apply_image, image, args.ksize);
				assert(xnu_x86_boot_kc_apply_local_relocations(
					       &args, &observed_layout, outer, 8,
					       collection, sizeof(collection), apply_image, args.ksize,
					       target_scratch, LOCAL_RELOC_COUNT, &apply_audit) == -ERANGE);
				assert(get_u32(apply_image + hib_offset + 0x100U) == 0xffffffffU);
				assert(get_u64(apply_image + kernel_target_offset) == original64);
				put_u32(collection + HIB_FILEOFF + 0x100U, original32);
				put_u32(image + hib_offset + 0x100U, original32);
			}
			free(apply_image);

			memcpy(saved_targets, image + hib_offset + 0x100U, 4);
			memcpy(saved_targets + 4, image + kernel_target_offset, 8);
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == 0);
			assert(audit.relocation_count == LOCAL_RELOC_COUNT &&
			       audit.width32_count == LOCAL_HIB_RELOC_COUNT &&
			       audit.width64_count == 1);
			assert(audit.table_disjoint_from_chain_metadata == 1);
			assert(audit.chained_target_disjointness_verified == 1);
			assert(memcmp(saved_targets, image + hib_offset + 0x100U, 4) == 0);
			assert(memcmp(saved_targets + 4, image + kernel_target_offset, 8) == 0);
			/* The initial chain word must also be protected. */
			put_u32(first_record, (xnu_boot_u32)(HIB_VA +
				FIXUPS_CHAIN_WORD_OFFSET - PRELINK_INFO_VA));
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ENOEXEC);
			put_u32(first_record, saved_address);
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize - 1,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -EINVAL);
			put_u32(last_record,
				(xnu_boot_u32)(HIB_VA + 0x100U - PRELINK_INFO_VA));
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ENOEXEC);
			put_u32(last_record, saved_last_address);
			put_u16(chain_record + 6, 12U);
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -EOPNOTSUPP);
			put_u16(chain_record + 6, saved_pointer_format);
			put_u16(chain_record + 22, 0x8000U);
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -EOPNOTSUPP);
			put_u16(chain_record + 22, FIXUPS_CHAIN_WORD_OFFSET);

			put_u32(first_record, 0x80000000U);
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ERANGE);
			put_u32(first_record, 0xffffffffU);
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ENOEXEC);
			put_u32(first_record, saved_address);
			put_u32(first_record + 4, saved_bits | (1U << 27));
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -EOPNOTSUPP);
			put_u32(first_record + 4, 1U << 25);
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -EOPNOTSUPP);
			put_u32(first_record, 0x7fffffffU);
			put_u32(first_record + 4, saved_bits);
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ENOEXEC);
			put_u32(first_record, saved_address);
			memcpy(changed_outer, outer, sizeof(outer));
			changed_outer[OUTER_HIB_INDEX].vmaddr = HIGH_ALIAS + 0xfffffff0ULL;
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, changed_outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ENOEXEC);
			changed_outer[OUTER_HIB_INDEX] = outer[OUTER_HIB_INDEX];
			changed_outer[2].vmaddr = HIGH_ALIAS + 0x01000000ULL;
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, changed_outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ENOEXEC);
			memcpy(changed_outer, outer, sizeof(outer));
			put_u32(first_record, (xnu_boot_u32)(FIXUPS_PA -
				((xnu_boot_u32)PRELINK_INFO_VA + args.kslide)));
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ENOEXEC);
			put_u32(first_record, saved_address);
			/* Hit only the second word, proving byte-stride chain traversal. */
			put_u32(first_record, (xnu_boot_u32)(HIB_VA +
				FIXUPS_CHAIN_WORD_OFFSET + 8U - PRELINK_INFO_VA));
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ENOEXEC);
			put_u32(first_record, saved_address);
			image[hib_offset + 0x100U] ^= 1;
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &observed_layout, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -EBADMSG);
			image[hib_offset + 0x100U] ^= 1;

			/* The parser bounds the table; preflight rejects its overlap with
			 * the chained-fixups metadata blob. */
			put_u32(dysymtab + 72, FIXUPS_FILEOFF);
			assert(xnu_macho_x86_64_parse(collection, sizeof(collection),
						      &changed) == 0);
			assert(xnu_x86_boot_kc_preflight_local_relocations(
				       &args, &changed, outer, outer_count,
				       collection, sizeof(collection), image, args.ksize,
				       target_scratch, LOCAL_RELOC_COUNT, &audit) == -ENOEXEC);
			put_u32(dysymtab + 72,
				LINKEDIT_FILEOFF + LINKEDIT_BYTES - 8U);
			assert(xnu_macho_x86_64_parse(collection, sizeof(collection),
						      &changed) == -ENOEXEC);
			put_u32(dysymtab + 72, saved_offset);
			put_u32(dysymtab + 68, 1);
			assert(xnu_macho_x86_64_parse(collection, sizeof(collection),
						      &changed) == -EOPNOTSUPP);
			put_u32(dysymtab + 68, saved_external);
			assert(xnu_macho_x86_64_parse(collection, sizeof(collection),
						      &changed) == 0);
			{
				xnu_boot_u32 old_ncmds = get_u32(collection + 16);
				xnu_boot_u32 old_command_bytes = get_u32(collection + 20);
				unsigned char *duplicate = collection + MACH_HEADER_BYTES +
					old_command_bytes;
				unsigned char saved_command[DYSYMTAB_COMMAND_BYTES];

				memcpy(saved_command, duplicate, sizeof(saved_command));
				put_u32(duplicate, 0xb);
				put_u32(duplicate + 4, DYSYMTAB_COMMAND_BYTES);
				put_u32(collection + 16, old_ncmds + 1U);
				put_u32(collection + 20,
					old_command_bytes + DYSYMTAB_COMMAND_BYTES);
				assert(xnu_macho_x86_64_parse(collection, sizeof(collection),
							      &changed) == -ENOEXEC);
				memcpy(duplicate, saved_command, sizeof(saved_command));
				put_u32(collection + 16, old_ncmds);
				put_u32(collection + 20, old_command_bytes);
				assert(xnu_macho_x86_64_parse(collection, sizeof(collection),
							      &changed) == 0);
			}
		}
		args.KC_hdrs_vaddr += PAGE_BYTES;
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 8) == -ENOEXEC);
		args.KC_hdrs_vaddr -= PAGE_BYTES;
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, OUTER_TEXT_BYTES,
						     image, args.ksize, scratch, 8) == -ENOEXEC);
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 3) == -EOPNOTSUPP);
		assert(xnu_x86_boot_kc_verify_staged(&args, image, args.ksize,
						     image, args.ksize, scratch, 8) == -EINVAL);
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize - 1, scratch, 8) == -EINVAL);
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize,
						     (struct xnu_macho_x86_64_segment *)(void *)image, 8) == -EINVAL);
		image[hib_offset + HIB_BYTES - 1] ^= 1;
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 8) == -EBADMSG);
		image[hib_offset + HIB_BYTES - 1] ^= 1;
		image[zero_offset] = 1;
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 8) == -EBADMSG);
		image[zero_offset] = 0;
		image[fixup_offset] ^= 1;
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 8) == -EBADMSG);
		image[fixup_offset] ^= 1;
		collection[FIXUPS_FILEOFF] ^= 1;
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 8) == -EBADMSG);
		collection[FIXUPS_FILEOFF] ^= 1;
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 8) == 0);
		/* Make the source header and its staged copy agree on conflicting segments. */
		{
			unsigned char *data_cmd = collection + MACH_HEADER_BYTES + FILESET_ENTRY_BYTES +
						  2 * SEGMENT_COMMAND_BYTES;
			xnu_boot_u64 outer_offset = OUTER_PA - args.kaddr;

			put_u64(data_cmd + 24, HIB_VA);
			memcpy(image + outer_offset, collection, OUTER_TEXT_BYTES);
			assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
							     image, args.ksize, scratch, 8) == -ENOEXEC);
			put_u64(data_cmd + 24, KERNEL_VA);
			put_u64(data_cmd + 40, PRELINK_INFO_FILEOFF);
			memcpy(image + outer_offset, collection, OUTER_TEXT_BYTES);
			assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
							     image, args.ksize, scratch, 8) == -ENOEXEC);
			put_u64(data_cmd + 40, KERNEL_FILEOFF);
			memcpy(image + outer_offset, collection, OUTER_TEXT_BYTES);
		}
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 8) == 0);
		/* The source and image agree, but header ownership must be __TEXT. */
		{
			unsigned char *text_name = collection + MACH_HEADER_BYTES + FILESET_ENTRY_BYTES + 8;
			unsigned char *hib_name = text_name + OUTER_HIB_INDEX * SEGMENT_COMMAND_BYTES;
			xnu_boot_u64 outer_offset = OUTER_PA - args.kaddr;

			memcpy(text_name, "__DATA", 6);
			memcpy(image + outer_offset, collection, OUTER_TEXT_BYTES);
			assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
							     image, args.ksize, scratch, 8) == -ENOEXEC);
			memcpy(text_name, "__TEXT", 6);
			memset(hib_name, 0, 16);
			memcpy(hib_name, "__TEXT", 6);
			memcpy(image + outer_offset, collection, OUTER_TEXT_BYTES);
			assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
							     image, args.ksize, scratch, 8) == -ENOEXEC);
			memset(hib_name, 0, 16);
			memcpy(hib_name, "__HIB", 5);
			text_name[7] = 'X';
			memcpy(image + outer_offset, collection, OUTER_TEXT_BYTES);
			assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
							     image, args.ksize, scratch, 8) == -ENOEXEC);
			text_name[7] = 0;
			memcpy(image + outer_offset, collection, OUTER_TEXT_BYTES);
		}
		assert(xnu_x86_boot_kc_verify_staged(&args, collection, sizeof(collection),
						     image, args.ksize, scratch, 8) == 0);
		free(image);
	}
	if (argc == 1) {
		unsigned char saved_fixups[80], saved_hib[17], saved_split[8];
		unsigned char *payload = collection + FIXUPS_FILEOFF;
		unsigned char *starts = payload + FIXUPS_STARTS_OFFSET;
		unsigned char *record = starts + FIXUPS_CHAIN_RECORD_OFFSET;
		unsigned char *hib_start = starts + 4 * (OUTER_HIB_INDEX + 1);
		unsigned char *linkedit_start = starts + 4 * (OUTER_LINKEDIT_INDEX + 1);
		xnu_boot_u64 validated_words = 0;

		memcpy(saved_fixups, payload, sizeof(saved_fixups));
		memcpy(saved_hib, collection + HIB_FILEOFF, sizeof(saved_hib));
		memcpy(saved_split, collection + HIB_FILEOFF + PAGE_BYTES - 4, sizeof(saved_split));
		memset(payload, 0, sizeof(saved_fixups));
		put_u32(payload + 4, FIXUPS_STARTS_OFFSET);
		put_u32(payload + 8, FIXUPS_BYTES);
		put_u32(payload + 12, FIXUPS_BYTES);
		put_u32(payload + 20, 1);
		put_u32(starts, outer_count);
		put_u32(hib_start, FIXUPS_CHAIN_RECORD_OFFSET);
		put_u32(record, 24);
		put_u16(record + 4, 4096);
		put_u16(record + 6, 11);
		put_u64(record + 8, HIB_VA - OUTER_TEXT_VA);
		put_u16(record + 20, 1);
		put_u16(record + 22, 0);
		put_u64(collection + HIB_FILEOFF, 0);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == 0);
		/* The format-11 next field advances in bytes, even when unaligned. */
		put_u64(collection + HIB_FILEOFF, 9ULL << 51);
		put_u64(collection + HIB_FILEOFF + 9, 0);
		assert(xnu_x86_boot_kc_validate_primary_chains_count(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection),
							       &validated_words) == 0);
		assert(validated_words == 2);
		put_u64(collection + HIB_FILEOFF + 9, 1ULL << 63);
		validated_words = 99;
		assert(xnu_x86_boot_kc_validate_primary_chains_count(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection),
							       &validated_words) == -EOPNOTSUPP);
		assert(validated_words == 99);
		put_u64(collection + HIB_FILEOFF + 9, 0);
		put_u64(collection + HIB_FILEOFF, 1ULL << 63);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -EOPNOTSUPP);
		put_u64(collection + HIB_FILEOFF, 7ULL << 51);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -ENOEXEC);
		put_u64(collection + HIB_FILEOFF, HIB_BYTES + 0x1000);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -ENOEXEC);
		put_u64(collection + HIB_FILEOFF, 0);
		put_u16(record + 6, 8);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -EOPNOTSUPP);
		put_u16(record + 6, 11);
		put_u32(starts, outer_count + 1);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -ENOEXEC);
		put_u32(starts, outer_count);
		put_u32(record, 22);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -ENOEXEC);
		put_u32(record, 24);
		put_u16(record + 22, 0x8000);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -EOPNOTSUPP);
		put_u16(record + 22, 0xffff);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -ENOEXEC);
		put_u16(record + 22, 0);
		put_u64(record + 8, 0);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -ENOEXEC);
		put_u64(record + 8, HIB_VA - OUTER_TEXT_VA);
		/* Exercise the boundary inside the real, non-overlapping __LINKEDIT. */
		{
			unsigned int page, in_page, pages;
			unsigned char before[8];
			unsigned char after[8];
			unsigned char *saved_payload = malloc(FIXUPS_BYTES);
			unsigned char *before_payload = payload;
			unsigned char *after_payload = payload + FIXUPS_BYTES;

			assert(saved_payload);
			memcpy(saved_payload, payload, FIXUPS_BYTES);
			memcpy(before, before_payload - sizeof(before), sizeof(before));
			memcpy(after, after_payload, sizeof(after));
			memset(payload, 0, FIXUPS_BYTES);
			put_u32(payload + 4, FIXUPS_STARTS_OFFSET);
			put_u32(payload + 8, FIXUPS_BYTES);
			put_u32(payload + 12, FIXUPS_BYTES);
			put_u32(payload + 20, 1);
			put_u32(starts, outer_count);
			put_u32(linkedit_start, FIXUPS_CHAIN_RECORD_OFFSET);
			page = (FIXUPS_FILEOFF + FIXUPS_BYTES - LINKEDIT_FILEOFF) / PAGE_BYTES;
			in_page = (FIXUPS_FILEOFF + FIXUPS_BYTES - LINKEDIT_FILEOFF) % PAGE_BYTES;
			pages = page + 1;
			put_u32(record, 22 + 2 * pages);
			put_u16(record + 4, PAGE_BYTES);
			put_u16(record + 6, 11);
			put_u64(record + 8, LINKEDIT_VA - OUTER_TEXT_VA);
			put_u16(record + 20, pages);
			for (i = 0; i < pages; i++)
				put_u16(record + 22 + 2 * i, 0xffff);
			/* A word ending at the payload start only touches its boundary. */
			put_u64(before_payload - 8, 0);
			page = (FIXUPS_FILEOFF - 8 - LINKEDIT_FILEOFF) / PAGE_BYTES;
			in_page = (FIXUPS_FILEOFF - 8 - LINKEDIT_FILEOFF) % PAGE_BYTES;
			put_u16(record + 22 + 2 * page, in_page);
			assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
								       &observed_layout, OUTER_TEXT_VA, outer,
								       outer_count, collection, sizeof(collection)) == 0);
			/* Moving the same word one byte forward overlaps the payload start. */
			put_u64(before_payload - 7, 0);
			put_u16(record + 22 + 2 * page, in_page + 1);
			assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
								       &observed_layout, OUTER_TEXT_VA, outer,
								       outer_count, collection, sizeof(collection)) == -ENOEXEC);
			memcpy(before_payload - sizeof(before), before, sizeof(before));
			/* A word beginning at the payload end only touches its boundary. */
			put_u64(after_payload, 0x30);
			page = (FIXUPS_FILEOFF + FIXUPS_BYTES - LINKEDIT_FILEOFF) / PAGE_BYTES;
			in_page = (FIXUPS_FILEOFF + FIXUPS_BYTES - LINKEDIT_FILEOFF) % PAGE_BYTES;
			pages = page + 1;
			for (i = 0; i < pages; i++)
				put_u16(record + 22 + 2 * i, 0xffff);
			put_u16(record + 22 + 2 * page, in_page);
			assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
								       &observed_layout, OUTER_TEXT_VA, outer,
								       outer_count, collection, sizeof(collection)) == 0);
			/* Moving the same word seven bytes back overlaps the payload. */
			put_u64(after_payload - 7, 0x30);
			put_u16(record + 22 + 2 * page, in_page - 7);
			assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
								       &observed_layout, OUTER_TEXT_VA, outer,
								       outer_count, collection, sizeof(collection)) == -ENOEXEC);
			memcpy(payload, saved_payload, FIXUPS_BYTES);
			memcpy(after_payload, after, sizeof(after));
			free(saved_payload);
		}
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, FIXUPS_FILEOFF + FIXUPS_BYTES - 1) == -ENOEXEC);
		leaf = ptd[OWNED_PA / LARGE_BYTES];
		ptd[OWNED_PA / LARGE_BYTES] &= ~2ULL;
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -EPERM);
		ptd[OWNED_PA / LARGE_BYTES] = leaf;
		/* Two individually bounded starts records must not overlap. */
		put_u32(starts + 4, FIXUPS_CHAIN_RECORD_OFFSET);
		put_u32(hib_start, FIXUPS_CHAIN_RECORD_OFFSET + 24);
		put_u32(record, 26);
		put_u64(record + 8, 0); /* __TEXT is the first segment. */
		put_u16(record + 22, 0xffff);
		put_u32(record + 24, 24);
		put_u16(record + 28, PAGE_BYTES);
		put_u16(record + 30, 11);
		put_u64(record + 32, HIB_VA - OUTER_TEXT_VA);
		put_u16(record + 44, 1);
		put_u16(record + 46, 0);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, outer,
							       outer_count, collection, sizeof(collection)) == -ENOEXEC);
		put_u32(starts + 4, 0);
		put_u32(hib_start, FIXUPS_CHAIN_RECORD_OFFSET);
		put_u32(record, 24);
		put_u64(record + 8, HIB_VA - OUTER_TEXT_VA);
		put_u16(record + 20, 1);
		put_u16(record + 22, 0);
		/* A terminal word may cross a page, while remaining file-backed. */
		memcpy(changed_outer, outer, sizeof(outer));
		changed_outer[OUTER_HIB_INDEX].vmsize += PAGE_BYTES;
		changed_outer[OUTER_HIB_INDEX].filesize += PAGE_BYTES;
		put_u32(record, 26);
		put_u16(record + 20, 2);
		put_u16(record + 22, PAGE_BYTES - 4);
		put_u16(record + 24, 0xffff);
		put_u64(collection + HIB_FILEOFF + PAGE_BYTES - 4, 0);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, changed_outer,
							       outer_count, collection, sizeof(collection)) == 0);
		leaf = ptd[OWNED_PA / LARGE_BYTES];
		for (i = 0; i < PAGE_ENTRIES; i++)
			pt[i] = (OWNED_PA + i * PAGE_BYTES) | 3;
		ptd[OWNED_PA / LARGE_BYTES] = (TABLE_PA + 6 * PAGE_BYTES) | 3;
		pt[(0x100000 / PAGE_BYTES) + 1] &= ~2ULL;
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, changed_outer,
							       outer_count, collection, sizeof(collection)) == -EPERM);
		ptd[OWNED_PA / LARGE_BYTES] = leaf;
		put_u16(record + 24, 0);
		assert(xnu_x86_boot_kc_validate_primary_chains(&args, &layout, &snapshot,
							       &observed_layout, OUTER_TEXT_VA, changed_outer,
							       outer_count, collection, sizeof(collection)) == -ENOEXEC);
		memcpy(payload, saved_fixups, sizeof(saved_fixups));
		memcpy(collection + HIB_FILEOFF, saved_hib, sizeof(saved_hib));
		memcpy(collection + HIB_FILEOFF + PAGE_BYTES - 4, saved_split, sizeof(saved_split));
	}
	if (argc == 5 || argc == 8) {
		int err = xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
						       &observed_layout, OUTER_TEXT_VA);

		if (!err) {
			err = xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot,
								  &observed_layout, OUTER_TEXT_VA,
								  outer, outer_count, sizeof(collection), 32);
			printf("entry_preflight_result=%d\n", err);
		}
		if (!err && argc == 8) {
			const struct xnu_macho_x86_64_segment *first = &observed_layout.segments[0];
			xnu_boot_u64 delta = observed_layout.fileset_fixups.dataoff -
				observed_layout.fileset_fixups.linkedit_fileoff;
			xnu_boot_u64 outer_pa = OUTER_TEXT_VA - HIGH_ALIAS + args.kslide;
			xnu_boot_u64 kernel_pa = first->vmaddr - HIGH_ALIAS + args.kslide;
			xnu_boot_u64 fixups_pa = observed_layout.fileset_fixups.linkedit_vmaddr +
				delta - HIGH_ALIAS + args.kslide;

			if (outer_pa != strtoull(argv[5], NULL, 0) ||
			    kernel_pa != strtoull(argv[6], NULL, 0) ||
			    fixups_pa != strtoull(argv[7], NULL, 0))
				err = -ERANGE;
		}
		printf("preflight_result=%d\n", err);
		if (err)
			return err == -ERANGE ? 34 : 1;
		puts("xnu x86 fileset bootstrap placement fixture passed");
		return 0;
	}
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == 0);
	assert(observed_layout.fileset_thread_state64_status ==
	       XNU_MACHO_X86_64_THREAD_STATE_VALID);
	assert(observed_layout.fileset_thread_rip == HIB_VA);
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &observed_layout,
					       OUTER_TEXT_VA, outer, outer_count,
					       sizeof(collection)) == 0);
	/* A format-11 primary target must resolve into owned, mapped bytes. */
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      0, 8, 0) == 0);
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      9ULL << 51, 8, XNU_X86_PAGE_EXEC) == 0);
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      HIB_BYTES - 8, 8, 0) == 0);
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      HIB_BYTES - 8, 9, 0) == -ENOEXEC);
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      1ULL << 63, 8, 0) == -EOPNOTSUPP);
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      1ULL << 30, 8, 0) == -EOPNOTSUPP);
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      HIB_BYTES + 0x1000, 1, 0) == -ENOEXEC);
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      0, 1, XNU_X86_PAGE_USER) == -EINVAL);
	memcpy(changed_outer, outer, sizeof(outer));
	changed_outer[outer_count] = changed_outer[OUTER_HIB_INDEX];
	changed_outer[outer_count].vmaddr = HIB_VA + 4;
	changed_outer[outer_count].vmsize = 4;
	changed_outer[outer_count].filesize = 4;
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      changed_outer, outer_count + 1, sizeof(collection),
						      0, 8, 0) == -ENOEXEC);
	leaf = ptd[OWNED_PA / LARGE_BYTES];
	ptd[OWNED_PA / LARGE_BYTES] |= 1ULL << 63;
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      0, 1, XNU_X86_PAGE_EXEC) == -EPERM);
	ptd[OWNED_PA / LARGE_BYTES] = (OWNED_PA + LARGE_BYTES) | 0x83;
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      outer, outer_count, sizeof(collection),
						      0, 1, 0) == -ERANGE);
	ptd[OWNED_PA / LARGE_BYTES] = leaf;
	memcpy(changed_outer, outer, sizeof(outer));
	changed_outer[OUTER_HIB_INDEX].filesize = 8;
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      changed_outer, outer_count, sizeof(collection),
						      7, 2, 0) == -ENOEXEC);
	for (i = 0; i < outer_count; i++) {
		changed_outer[i].vmaddr = ~(xnu_boot_u64)0 - 16;
		changed_outer[i].vmsize = 0;
		changed_outer[i].filesize = 0;
	}
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      changed_outer, outer_count, sizeof(collection),
						      32, 1, 0) == -ERANGE);
	memcpy(changed_outer, outer, sizeof(outer));
	changed_outer[OUTER_HIB_INDEX].vmsize += PAGE_BYTES;
	changed_outer[OUTER_HIB_INDEX].filesize += PAGE_BYTES;
	leaf = ptd[OWNED_PA / LARGE_BYTES];
	for (i = 0; i < PAGE_ENTRIES; i++)
		pt[i] = (OWNED_PA + i * PAGE_BYTES) | 3;
	ptd[OWNED_PA / LARGE_BYTES] = (TABLE_PA + 6 * PAGE_BYTES) | 3;
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      changed_outer, outer_count, sizeof(collection),
						      HIB_BYTES - 16, 32, XNU_X86_PAGE_EXEC) == 0);
	pt[(0x100000 / PAGE_BYTES) + 1] |= 1ULL << 63;
	assert(xnu_x86_boot_kc_validate_primary_target(&args, &layout, &snapshot,
						      changed_outer, outer_count, sizeof(collection),
						      HIB_BYTES - 16, 32, XNU_X86_PAGE_EXEC) == -EPERM);
	ptd[OWNED_PA / LARGE_BYTES] = leaf;

	/* A complete entry window must remain file-backed and executable. */
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &observed_layout,
						    OUTER_TEXT_VA, outer, outer_count,
						    sizeof(collection), 32) == 0);
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &observed_layout,
						    OUTER_TEXT_VA, outer, outer_count,
						    sizeof(collection), 0) == -EINVAL);
	changed = observed_layout;
	changed.fileset_thread_rip = HIB_VA + HIB_BYTES - 16;
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &changed,
						    OUTER_TEXT_VA, outer, outer_count,
						    sizeof(collection), 16) == 0);
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &changed,
						    OUTER_TEXT_VA, outer, outer_count,
						    sizeof(collection), 17) == -ENOEXEC);
	memcpy(changed_outer, outer, sizeof(outer));
	changed_outer[OUTER_HIB_INDEX].vmsize += PAGE_BYTES;
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &changed,
						    OUTER_TEXT_VA, changed_outer, outer_count,
						    sizeof(collection), 16) == 0);
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &changed,
						    OUTER_TEXT_VA, changed_outer, outer_count,
						    sizeof(collection), 17) == -ENOEXEC);
	changed.fileset_thread_rip = ~(xnu_boot_u64)0;
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &changed,
					       OUTER_TEXT_VA, outer, outer_count,
					       sizeof(collection)) == -ENOEXEC);
	changed.fileset_thread_rip = ~(xnu_boot_u64)0 - 15;
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &changed,
						    OUTER_TEXT_VA, outer, outer_count,
						    sizeof(collection), 32) == -ERANGE);
	changed = observed_layout;
	changed.fileset_thread_rip = HIB_VA + HIB_BYTES - 16;
	memcpy(changed_outer, outer, sizeof(outer));
	changed_outer[OUTER_HIB_INDEX].vmsize += PAGE_BYTES;
	changed_outer[OUTER_HIB_INDEX].filesize += PAGE_BYTES;
	changed_outer[outer_count] = changed_outer[OUTER_HIB_INDEX];
	changed_outer[outer_count].vmaddr = changed.fileset_thread_rip + 16;
	changed_outer[outer_count].vmsize = 16;
	changed_outer[outer_count].filesize = 16;
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &changed,
						    OUTER_TEXT_VA, changed_outer, outer_count + 1,
						    sizeof(collection), 32) == -ENOEXEC);
	/* First page executable, second page NX: checking RIP alone is insufficient. */
	leaf = ptd[OWNED_PA / LARGE_BYTES];
	for (i = 0; i < PAGE_ENTRIES; i++)
		pt[i] = (OWNED_PA + i * PAGE_BYTES) | 3;
	ptd[OWNED_PA / LARGE_BYTES] = (TABLE_PA + 6 * PAGE_BYTES) | 3;
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &changed,
						    OUTER_TEXT_VA, changed_outer, outer_count,
						    sizeof(collection), 32) == 0);
	pt[(0x100000 / PAGE_BYTES) + 1] |= 1ULL << 63;
	assert(xnu_x86_boot_kc_validate_entry_span(&args, &layout, &snapshot, &changed,
						    OUTER_TEXT_VA, changed_outer, outer_count,
						    sizeof(collection), 32) == -EPERM);
	ptd[OWNED_PA / LARGE_BYTES] = leaf;
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &observed_layout,
					       OUTER_TEXT_VA, NULL, outer_count,
					       sizeof(collection)) == -EINVAL);
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &observed_layout,
					       OUTER_TEXT_VA, outer,
					       XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS + 1,
					       sizeof(collection)) == -EINVAL);
	changed = observed_layout;
	changed.fileset_thread_state64_status = XNU_MACHO_X86_64_THREAD_STATE_ABSENT;
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &changed,
					       OUTER_TEXT_VA, outer, outer_count,
					       sizeof(collection)) == -EOPNOTSUPP);
	changed = observed_layout;
	changed.fileset_thread_rip = HIB_VA + HIB_BYTES;
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &changed,
					       OUTER_TEXT_VA, outer, outer_count,
					       sizeof(collection)) == -ENOEXEC);
	memcpy(changed_outer, outer, sizeof(outer));
	changed_outer[OUTER_HIB_INDEX].initprot = 3;
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &observed_layout,
					       OUTER_TEXT_VA, changed_outer, outer_count,
					       sizeof(collection)) == -ENOEXEC);
	changed_outer[OUTER_HIB_INDEX].initprot = 5;
	changed_outer[OUTER_HIB_INDEX].maxprot = 3;
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &observed_layout,
					       OUTER_TEXT_VA, changed_outer, outer_count,
					       sizeof(collection)) == -ENOEXEC);
	memcpy(changed_outer, outer, sizeof(outer));
	changed_outer[OUTER_HIB_INDEX].filesize = 0;
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &observed_layout,
					       OUTER_TEXT_VA, changed_outer, outer_count,
					       sizeof(collection)) == -ENOEXEC);
	memcpy(changed_outer, outer, sizeof(outer));
	changed_outer[outer_count] = changed_outer[OUTER_HIB_INDEX];
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &observed_layout,
					       OUTER_TEXT_VA, changed_outer, outer_count + 1,
					       sizeof(collection)) == -ENOEXEC);
	leaf = ptd[(OWNED_PA + 0x100000) / LARGE_BYTES];
	ptd[(OWNED_PA + 0x100000) / LARGE_BYTES] |= 1ULL << 63;
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &observed_layout,
					       OUTER_TEXT_VA, outer, outer_count,
					       sizeof(collection)) == -EPERM);
	ptd[(OWNED_PA + 0x100000) / LARGE_BYTES] = leaf;
	ptd[(OWNED_PA + 0x100000) / LARGE_BYTES] = (OWNED_PA + LARGE_BYTES) | 0x83;
	assert(xnu_x86_boot_kc_validate_entry(&args, &layout, &snapshot, &observed_layout,
					       OUTER_TEXT_VA, outer, outer_count,
					       sizeof(collection)) == -ERANGE);
	ptd[(OWNED_PA + 0x100000) / LARGE_BYTES] = leaf;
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

	make_kernel_commands(0);
	assert(xnu_macho_x86_64_parse(collection, sizeof(collection), &changed) == 0);
	assert(changed.kernel_entry_segment_count == observed_layout.kernel_entry_segment_count);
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

	assert(memcmp(collection + FIXUPS_FILEOFF, expected_fixup_bytes,
		      sizeof(expected_fixup_bytes)) == 0);
	/* Byte corruption fails the separate byte identity check, while PTE
	 * permission evidence correctly remains unchanged and reports no PTE error.
	 */
	collection[FIXUPS_FILEOFF] ^= 0xff;
	assert(memcmp(collection + FIXUPS_FILEOFF, expected_fixup_bytes,
		      sizeof(expected_fixup_bytes)) != 0);
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == 0);
	collection[FIXUPS_FILEOFF] ^= 0xff;

	leaf = ptd[OUTER_PA / LARGE_BYTES];
	ptd[OUTER_PA / LARGE_BYTES] &= ~2ULL;
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == -EPERM);

	/* Use 4 KiB leaves to make only the second kernel-header page read-only. */
	for (i = 0; i < PAGE_ENTRIES; i++)
		pt[i] = (OUTER_PA + i * PAGE_BYTES) | 3;
	ptd[OUTER_PA / LARGE_BYTES] = (TABLE_PA + 6 * PAGE_BYTES) | 3;
	assert(xnu_x86_page_table_audit(&snapshot, OWNED_PA, OWNED_BYTES) == 0);
	assert(xnu_x86_boot_kc_validate(&args, &layout, &snapshot,
					&observed_layout, OUTER_TEXT_VA) == 0);
	pt[kernel_page + 1] &= ~2ULL;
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

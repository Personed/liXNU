// SPDX-License-Identifier: GPL-2.0-only
/* Disposable boot test of the pinned x86 XNU EFI consumers. */
#include <linux/crc32.h>
#include <linux/mm.h>
#include <asm/pgtable.h>
#include "lixnu_bootkc_stage.h"
#include "lixnu-reader-include/boot.h"
#include "lixnu-reader-include/efi.h"

static struct {
	const boot_args *bootArgs;
} PE_state;
static void *gPEEFIRuntimeServices;
static void *gPEEFISystemTable;
static bool runtime_map_requested;

static void *lease_address(u64 pa)
{
	u64 base = PE_state.bootArgs->MemoryMap - PAGE_SIZE;

	/* The caller checked the complete EFI and memory-map spans. */
	BUG_ON(pa < base || pa - base >= LIXNU_BOOTKC_METADATA_PAGES * PAGE_SIZE);
	return (void *)(LIXNU_BOOTKC_HIGH_ALIAS | pa);
}

static u32 boot_crc32(u32 initial, const void *data, size_t size)
{
	return crc32_le(initial ^ ~0U, data, size) ^ ~0U;
}

typedef unsigned long vm_offset_t;
typedef u64 vm_map_offset_t;

#undef crc32
#define crc32 boot_crc32
#define assert(test) BUG_ON(!(test))
#define DPRINTF(...) do { } while (0)
#define kprintf(...) pr_debug(__VA_ARGS__)
#define FALSE false
#define VM_MIN_KERNEL_ADDRESS LIXNU_BOOTKC_HIGH_ALIAS
#define PHYSMAP_PTOV(pa) lease_address(pa)
#define ml_static_ptovirt(pa) lease_address(pa)
#define i386_ptob(pages) ((unsigned long)(pages) << PAGE_SHIFT)
#define round_page(bytes) PAGE_ALIGN(bytes)
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define VM_PROT_EXECUTE 4
#define VM_WIMG_USE_DEFAULT 0
#define VM_WIMG_IO 1

static void pmap_map_bd(vm_offset_t va, vm_map_offset_t start, vm_map_offset_t end,
			unsigned int prot, unsigned int wimg)
{
	/* This profile never delegates mappings to foreign code. */
	runtime_map_requested = true;
}

u64 efi_get_rsdp_physaddr(void);
#include "lixnu-reader-include/model_dep_efi.inc"

/*
 * Offsets in the digest-pinned 25G342 staging image. The EFI lookup's
 * direct calls remain inside the image, including crc32 and bcmp.
 */
#define BOOTKC_STATIC_PTOVIRT	0x3cd340
#define BOOTKC_EFI_LOOKUP	0x3dd4c0
#define BOOTKC_CRC32		0x433f80
#define BOOTKC_CRC32_END		0x434003
#define BOOTKC_CRC32_TABLE	0xabf500
#define BOOTKC_BCMP		0x38a160
#define BOOTKC_ACPI_GUIDS	0x10c808c
#define BOOTKC_PE_BOOT_ARGS	0x12aa8f0
#define BOOTKC_PHYSMAP_BASE	0x127e3b8
#define BOOTKC_PHYSMAP_MAX	0x10df820

static bool __init bootkc_page_matches(unsigned long address, unsigned long access)
{
	const unsigned long mask = _PAGE_PRESENT | _PAGE_USER | _PAGE_RW | _PAGE_NX;
	unsigned int level;
	pte_t *pte = lookup_address(address, &level);

	return pte && level == PG_LEVEL_4K && (pte_val(*pte) & mask) == access;
}

static bool __init bootkc_efi_permissions(unsigned long image)
{
	const unsigned long text[] = {
		BOOTKC_STATIC_PTOVIRT, BOOTKC_EFI_LOOKUP, BOOTKC_CRC32,
		BOOTKC_CRC32_END, BOOTKC_CRC32_TABLE, BOOTKC_BCMP,
	};
	const unsigned long data[] = {
		BOOTKC_ACPI_GUIDS, BOOTKC_PE_BOOT_ARGS, BOOTKC_PHYSMAP_BASE, BOOTKC_PHYSMAP_MAX,
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(text); i++)
		if (!bootkc_page_matches(image + text[i], _PAGE_PRESENT))
			return false;
	for (i = 0; i < ARRAY_SIZE(data); i++)
		if (!bootkc_page_matches(image + data[i], _PAGE_PRESENT | _PAGE_RW | _PAGE_NX))
			return false;
	return true;
}

static bool __init lookup_matches(u64 (*bootkc_lookup)(void), u64 expected)
{
	return efi_get_rsdp_physaddr() == expected && bootkc_lookup() == expected;
}

int __init lixnu_bootkc_invoke_efi(const void *view, unsigned long image)
{
	const boot_args *args = view;
	EFI_SYSTEM_TABLE_64 *system = (void *)view + 3 * PAGE_SIZE;
	EFI_CONFIGURATION_TABLE_64 *config = (void *)(system + 1);
	unsigned long (*bootkc_ptovirt)(u64) = (void *)(image + BOOTKC_STATIC_PTOVIRT);
	u64 (*bootkc_lookup)(void) = (void *)(image + BOOTKC_EFI_LOOKUP);
	u64 *bootkc_args = (void *)(image + BOOTKC_PE_BOOT_ARGS);
	u64 *physmap_base = (void *)(image + BOOTKC_PHYSMAP_BASE);
	u64 *physmap_max = (void *)(image + BOOTKC_PHYSMAP_MAX);
	EFI_SYSTEM_TABLE_64 saved_system;
	EFI_CONFIGURATION_TABLE_64 saved_config;
	u64 saved_args, saved_base, saved_max;
	u64 expected_rsdp = args->efiSystemTable + sizeof(*system) + sizeof(*config);
	int err = -EBADMSG;

	BUILD_BUG_ON(offsetof(boot_args, efiSystemTable) != 0x450);
	if (IS_ENABLED(CONFIG_X86_KERNEL_IBT) || IS_ENABLED(CONFIG_CFI_CLANG))
		return -EOPNOTSUPP;
	if (image != (LIXNU_BOOTKC_HIGH_ALIAS | 0x02100000UL) || !bootkc_efi_permissions(image))
		return -EACCES;

	/* Called only after the high-alias platform validator checks the spans,
	 * graph, CRC and mode. XNU changes the table CRC in place.
	 */
	if (args->efiMode != kBootArgsEfiMode64 || args->Version != kBootArgsVersion2 ||
	    args->MemoryMapDescriptorSize != sizeof(EfiMemoryRange) ||
	    args->efiRuntimeServicesPageCount || system->RuntimeServices ||
	    system->Hdr.HeaderSize != sizeof(*system) || system->NumberOfTableEntries != 1 ||
	    system->ConfigurationTable != args->efiSystemTable + sizeof(*system) ||
	    config->VendorTable != expected_rsdp)
		return -ERANGE;

	if (bootkc_ptovirt(args->MemoryMap - PAGE_SIZE) != (unsigned long)view ||
	    bootkc_ptovirt(args->efiSystemTable) != (unsigned long)system)
		return -EIO;

	saved_system = *system;
	saved_config = *config;
	saved_args = READ_ONCE(*bootkc_args);
	saved_base = READ_ONCE(*physmap_base);
	saved_max = READ_ONCE(*physmap_max);
	WRITE_ONCE(*bootkc_args, (unsigned long)view);
	WRITE_ONCE(*physmap_base, LIXNU_BOOTKC_HIGH_ALIAS);
	WRITE_ONCE(*physmap_max, (unsigned long)view + LIXNU_BOOTKC_METADATA_PAGES * PAGE_SIZE);
	PE_state.bootArgs = args;
	efi_init();
	if (gPEEFISystemTable != system || gPEEFIRuntimeServices || runtime_map_requested ||
	    !lookup_matches(bootkc_lookup, expected_rsdp) ||
	    memcmp(&saved_system, system, sizeof(*system)))
		goto restore;

	/* A real efiboot can rewrite these two pointers as high virtual addresses. */
	system->ConfigurationTable |= LIXNU_BOOTKC_HIGH_ALIAS;
	config->VendorTable |= LIXNU_BOOTKC_HIGH_ALIAS;
	system->Hdr.CRC32 = 0;
	system->Hdr.CRC32 = boot_crc32(0, system, sizeof(*system));
	if (!lookup_matches(bootkc_lookup, expected_rsdp))
		goto restore;
	memset(&config->VendorGuid, 0, sizeof(config->VendorGuid));
	if (!lookup_matches(bootkc_lookup, 0))
		goto restore;
	*config = saved_config;
	*system = saved_system;
	system->Hdr.CRC32 ^= 1;
	gPEEFISystemTable = NULL;
	efi_init();
	if (gPEEFISystemTable || gPEEFIRuntimeServices || runtime_map_requested ||
	    !lookup_matches(bootkc_lookup, 0) || system->Hdr.CRC32 != (saved_system.Hdr.CRC32 ^ 1))
		goto restore;
	err = 0;

restore:
	*system = saved_system;
	*config = saved_config;
	WRITE_ONCE(*bootkc_args, saved_args);
	WRITE_ONCE(*physmap_base, saved_base);
	WRITE_ONCE(*physmap_max, saved_max);
	PE_state.bootArgs = NULL;
	gPEEFISystemTable = NULL;
	gPEEFIRuntimeServices = NULL;
	runtime_map_requested = false;
	if (!err)
		pr_info("LIXNU_BOOTKC_XNU_EFI rsdp=%#llx physical=verified virtual=verified bad_crc=refused missing_guid=refused runtime=absent\n",
			expected_rsdp);
	if (!err)
		pr_info("LIXNU_BOOTKC_TAHOE_EFI entry=%#lx rsdp=%#llx ptovirt=verified globals=restored\n",
			image + BOOTKC_EFI_LOOKUP, expected_rsdp);
	return err;
}

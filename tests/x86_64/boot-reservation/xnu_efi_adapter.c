// SPDX-License-Identifier: GPL-2.0-only
/* Disposable boot test of the pinned x86 XNU EFI consumers. */
#include <linux/crc32.h>
#include <linux/mm.h>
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

int __init lixnu_bootkc_invoke_efi(const void *view)
{
	const boot_args *args = view;
	EFI_SYSTEM_TABLE_64 *system = (void *)view + 3 * PAGE_SIZE;
	EFI_CONFIGURATION_TABLE_64 *config = (void *)(system + 1);
	EFI_SYSTEM_TABLE_64 saved_system;
	EFI_CONFIGURATION_TABLE_64 saved_config;
	u64 expected_rsdp = args->efiSystemTable + sizeof(*system) + sizeof(*config);
	int err = -EBADMSG;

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

	saved_system = *system;
	saved_config = *config;
	PE_state.bootArgs = args;
	efi_init();
	if (gPEEFISystemTable != system || gPEEFIRuntimeServices || runtime_map_requested ||
	    efi_get_rsdp_physaddr() != expected_rsdp || memcmp(&saved_system, system, sizeof(*system)))
		goto restore;

	/* A real efiboot can rewrite these two pointers as high virtual addresses. */
	system->ConfigurationTable |= LIXNU_BOOTKC_HIGH_ALIAS;
	config->VendorTable |= LIXNU_BOOTKC_HIGH_ALIAS;
	system->Hdr.CRC32 = 0;
	system->Hdr.CRC32 = boot_crc32(0, system, sizeof(*system));
	if (efi_get_rsdp_physaddr() != expected_rsdp)
		goto restore;
	memset(&config->VendorGuid, 0, sizeof(config->VendorGuid));
	if (efi_get_rsdp_physaddr())
		goto restore;
	*config = saved_config;
	*system = saved_system;
	system->Hdr.CRC32 ^= 1;
	gPEEFISystemTable = NULL;
	efi_init();
	if (gPEEFISystemTable || gPEEFIRuntimeServices || runtime_map_requested ||
	    efi_get_rsdp_physaddr() || system->Hdr.CRC32 != (saved_system.Hdr.CRC32 ^ 1))
		goto restore;
	err = 0;

restore:
	*system = saved_system;
	*config = saved_config;
	PE_state.bootArgs = NULL;
	gPEEFISystemTable = NULL;
	gPEEFIRuntimeServices = NULL;
	runtime_map_requested = false;
	if (!err)
		pr_info("LIXNU_BOOTKC_XNU_EFI rsdp=%#llx physical=verified virtual=verified bad_crc=refused missing_guid=refused runtime=absent\n",
			expected_rsdp);
	return err;
}

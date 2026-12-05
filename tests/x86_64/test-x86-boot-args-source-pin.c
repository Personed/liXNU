// SPDX-License-Identifier: APSL-2.0
/* Compile-only comparison with the pinned, unmodified XNU boot.h. */
#include <stddef.h>
#include "boot.h"
#include "../../xnu-ko/x86_64_boot_args.h"

#if !defined(__x86_64__) || __SIZEOF_POINTER__ != 8
#error "The boot argument comparison requires the x86_64 LP64 ABI"
#endif

#define CHECK_LAYOUT(source, local) \
	_Static_assert(sizeof(source) == sizeof(local), #source " size"); \
	_Static_assert(_Alignof(source) == _Alignof(local), #source " alignment")
#define CHECK_MEMBER(source, local, field) \
	_Static_assert(offsetof(source, field) == offsetof(local, field), \
		       #source "." #field " offset"); \
	_Static_assert(sizeof(((source *)0)->field) == sizeof(((local *)0)->field), \
		       #source "." #field " size")

CHECK_LAYOUT(boot_args, struct xnu_x86_boot_args);
#define MEMBER(field) CHECK_MEMBER(boot_args, struct xnu_x86_boot_args, field)
MEMBER(Revision);
MEMBER(Version);
MEMBER(efiMode);
MEMBER(debugMode);
MEMBER(flags);
MEMBER(CommandLine);
MEMBER(MemoryMap);
MEMBER(MemoryMapSize);
MEMBER(MemoryMapDescriptorSize);
MEMBER(MemoryMapDescriptorVersion);
MEMBER(VideoV1);
MEMBER(deviceTreeP);
MEMBER(deviceTreeLength);
MEMBER(kaddr);
MEMBER(ksize);
MEMBER(efiRuntimeServicesPageStart);
MEMBER(efiRuntimeServicesPageCount);
MEMBER(efiRuntimeServicesVirtualPageStart);
MEMBER(efiSystemTable);
MEMBER(kslide);
MEMBER(performanceDataStart);
MEMBER(performanceDataSize);
MEMBER(keyStoreDataStart);
MEMBER(keyStoreDataSize);
MEMBER(bootMemStart);
MEMBER(bootMemSize);
MEMBER(PhysicalMemorySize);
MEMBER(FSBFrequency);
MEMBER(pciConfigSpaceBaseAddress);
MEMBER(pciConfigSpaceStartBusNumber);
MEMBER(pciConfigSpaceEndBusNumber);
MEMBER(csrActiveConfig);
MEMBER(csrCapabilities);
MEMBER(boot_SMC_plimit);
MEMBER(bootProgressMeterStart);
MEMBER(bootProgressMeterEnd);
MEMBER(Video);
MEMBER(apfsDataStart);
MEMBER(apfsDataSize);
MEMBER(KC_hdrs_vaddr);
MEMBER(arvRootHashStart);
MEMBER(arvRootHashSize);
MEMBER(arvManifestStart);
MEMBER(arvManifestSize);
MEMBER(bsARVRootHashStart);
MEMBER(bsARVRootHashSize);
MEMBER(bsARVManifestStart);
MEMBER(bsARVManifestSize);
MEMBER(__reserved4);
#undef MEMBER

CHECK_LAYOUT(EfiMemoryRange, struct xnu_x86_efi_memory_range);
#define MEMBER(field) CHECK_MEMBER(EfiMemoryRange, struct xnu_x86_efi_memory_range, field)
MEMBER(Type);
MEMBER(Pad);
MEMBER(PhysicalStart);
MEMBER(VirtualStart);
MEMBER(NumberOfPages);
MEMBER(Attribute);
#undef MEMBER

CHECK_LAYOUT(Boot_VideoV1, struct xnu_x86_boot_video_v1);
#define MEMBER(field) CHECK_MEMBER(Boot_VideoV1, struct xnu_x86_boot_video_v1, field)
MEMBER(v_baseAddr);
MEMBER(v_display);
MEMBER(v_rowBytes);
MEMBER(v_width);
MEMBER(v_height);
MEMBER(v_depth);
#undef MEMBER

CHECK_LAYOUT(Boot_Video, struct xnu_x86_boot_video);
#define MEMBER(field) CHECK_MEMBER(Boot_Video, struct xnu_x86_boot_video, field)
MEMBER(v_display);
MEMBER(v_rowBytes);
MEMBER(v_width);
MEMBER(v_height);
MEMBER(v_depth);
MEMBER(v_rotate);
MEMBER(v_resv_byte);
MEMBER(v_resv);
MEMBER(v_baseAddr);
#undef MEMBER

_Static_assert(XNU_X86_BOOT_ARGS_VERSION == kBootArgsVersion, "boot version");
_Static_assert(XNU_X86_BOOT_ARGS_REVISION == kBootArgsRevision0, "base revision");
_Static_assert(XNU_X86_BOOT_ARGS_MAX_REVISION == kBootArgsRevision1, "max revision");
_Static_assert(XNU_X86_BOOT_ARGS_EFI_MODE_64 == kBootArgsEfiMode64, "64-bit EFI mode");
_Static_assert(XNU_X86_BOOT_ARGS_COMMAND_LINE_SIZE == BOOT_LINE_LENGTH, "command line length");

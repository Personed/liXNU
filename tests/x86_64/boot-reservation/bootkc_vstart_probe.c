// SPDX-License-Identifier: GPL-2.0-only
/* Cooperative BSP checkpoint for the digest-pinned 25G342 test image. */
#include <crypto/sha2.h>
#include <linux/math64.h>
#include <linux/mm.h>
#include <linux/random.h>
#include <linux/sizes.h>
#include <linux/sort.h>
#include <linux/unaligned.h>
#include <asm/apic.h>
#include <asm/pgtable.h>
#include <asm/processor.h>
#include <asm/tsc.h>
#include "lixnu_bootkc_stage.h"
#include "x86_64_boot_args.h"

#define VSTART_IMAGE_VA		0xffffff8002100000UL
#define VSTART_ENTRY		0x3c6990
#define VSTART_FIRST_LIDT	0x3c6a16
#define VSTART_BOOT_IDT		0x3a000
#define VSTART_FIX_DESC		0x3b9fb0
#define VSTART_FIX_DESC_END	0x3ba07d
#define VSTART_BOOT_IDTR	0x121700
#define VSTART_BOOT_ARGS_SLOT	0x1309e48
#define VSTART_PHYSFREE		0x1248c10
#define VSTART_SERIAL_CALL	0x3c6a51
#define VSTART_AFTER_HEADER	0x3c6abf
#define VSTART_AP_PATH		0x3c69a6
#define VSTART_SEED_STUB	0x3c69d0
#define VSTART_SAVE_PHYSMAPS	0x3c7573
#define VSTART_SAVE_STUB	0x3c6ae6
#define VSTART_RESUME_CR3	0x3c7581
#define VSTART_CPU_DESC_INIT	0x3ba080
#define VSTART_CPU_DESC_LOAD	0x3babe0
#define VSTART_CPU_SYSCALL_INIT	0x3bac60
#define VSTART_STOP_CPU_DESC	0x3c75d2
#define VSTART_BSP_EXIT		0x3c75e3
#define VSTART_EARLY_BOOT	0x10de458
#define VSTART_INIT_WRAPPER	0x1eb1b0
#define VSTART_WRAPPER_RETURN	0x1eb1b8
#define VSTART_I386_INIT	0xab15c0
#define VSTART_STOP_I386_INIT	0xab16d2
#define VSTART_PERF_TRACE	0xab163b
#define VSTART_MCA_CALL		0xab166a
#define VSTART_BOOT_CPU_ID	0x170370
#define VSTART_TRACE_CONTROL	0x1375b8
#define VSTART_TRACE_BUFFER	0x131b000
#define VSTART_STARTUP_BOOTSTRAP	0xaa81f3
#define VSTART_STOP_DISPATCH	0xaa83c8
#define VSTART_DISPATCH_LIMIT	0xaa835c
#define VSTART_DISPATCH		0xaa832e
#define VSTART_BOOTSTRAP_BOUNDS	0x1e6788
#define VSTART_STARTUP_POINTER	0x1e6798
#define VSTART_STATIC_IF_HOOK	0x1368db0
#define VSTART_STATIC_IF_ENTRY	0x258640
#define VSTART_STATIC_IF_SITES	0x1369568
#define VSTART_STARTUP_CURSOR	0x132c5b0
#define VSTART_STARTUP_PHASE	0x15ce04
#define VSTART_TRACED_PHASE	0x12b8fa8
#define VSTART_TUNABLES_NAME_SLOT	0x118988
#define VSTART_TUNABLES_NAME	0xb544b1
#define VSTART_TIMEOUT_RECORD	0x134df78
#define VSTART_TIMEOUT_ENTRY	0xaa817a
#define VSTART_TIMEOUT_STATE	0x12b8f68
#define VSTART_TUNABLE_ENTRY	0xaa86a7
#define VSTART_TUNABLE_NAMES	0x1365e60
#define VSTART_TUNABLE_FIRST	0x1365e78
#define VSTART_TUNABLE_END	0x1368db0
#define VSTART_TUNABLE_COUNT	191
#define VSTART_DISPATCH_COUNT	(VSTART_TUNABLE_COUNT + 1)
#define VSTART_OSLOG_SIZE	0x1426e8
#define VSTART_IMAGE_BYTES	(16504UL * PAGE_SIZE)
#define VSTART_STARTUP_TABLE	0x134cac0
#define VSTART_STARTUP_END	0x135fdb0
#define VSTART_STARTUP_BYTES	(VSTART_STARTUP_END - VSTART_STARTUP_TABLE)
#define VSTART_BOOT_STACK_BYTES	SZ_16K
#define VSTART_BOUNDED_RECORD	(VSTART_EXCEPTION_TOP - VSTART_BOOT_STACK_BYTES)
#define VSTART_TRACE_COUNT	3
#define VSTART_TSC_INIT		0x3d8b20
#define VSTART_RTCLOCK_INIT	0x3d3dc0
#define VSTART_TSC_PRINT	0x3d8c4f
#define VSTART_INIT_GLOBAL	0x1305f48
#define VSTART_INIT_STACK_LOCAL	0x48
#define VSTART_CPUID_INFO	0x1307100
#define VSTART_CPUID_FEATURES	0x1307158
#define VSTART_CPUID_CACHE	0x1307368
#define VSTART_CPUID_READY	0x1307370
#define VSTART_VMM_CACHE	0x1307378
#define VSTART_VMM_INFO		0x1307380
#define VSTART_BUS_CLOCK	0x1249160
#define VSTART_TSC_CLOCK	0x129fa68
#define VSTART_TSC_SCALE	0x12a0930
#define VSTART_TSC_INVERSE	0x1251c28
#define VSTART_NANOTIME		0x10e51c0
#define VSTART_CLOCK_COPIES	0x12492e0
#define VSTART_COMMPAGE_CLOCK	0x1309f20
#define VSTART_NO_FILESET	0x3c69b8
#define VSTART_OUTER_HEADER	0x100000
#define VSTART_OUTER_COMMANDS_END 0x10ea07
#define VSTART_KERNEL_HEADER	0x1e8000
#define VSTART_KC_SETTER	0xa68770
#define VSTART_KC_KIND_MAP	0xaea3e0
#define VSTART_KC_BASE_SLOT	0x12aa6f0
#define VSTART_KC_HEADER_SLOT	0x12aa710
#define VSTART_KC_SLIDE_SLOT	0x12aa730
#define VSTART_KC_NONLINK_END	0x12aa6e8
#define VSTART_BSP_GATES	32
#define VSTART_ADT_STATE	0x1af3f0
#define VSTART_PE_STATE		0x12aa788
#define VSTART_DEBUG_FLAGS	0x1329810
#define VSTART_CPU_FACTOR	0x10e90b8
#define VSTART_PT_GLOBALS	0x1248bf8
#define VSTART_FIRST_AVAIL	0x1248c68
#define VSTART_PHYSMAP_BASE	0x127e3b8
#define VSTART_PHYSMAP_MAX	0x10df820
#define VSTART_HIB_DESC		0xb000
#define VSTART_HIB_VECTORS	0x94000
#define VSTART_SLIDE		SZ_32M
#define VSTART_UNSLID_HIB	0xffffff8000100000UL
#define VSTART_HIB_ENTRY_POINTERS	0x1e6760
#define VSTART_HIB_SYSCALL	0x2730
#define VSTART_HIB_SYSENTER	0x27b0
#define VSTART_CPU0_PTR		0x10ca060
#define VSTART_MASTER_PTR	0x106eda0
#define VSTART_MASTER_CPU	0x106ee80
#define VSTART_NCPUS_LOCK	0x1248520
#define VSTART_NCPUS_MUTEX	0x10ec778
#define VSTART_HIB_BOUNDS	0x1248c38
#define VSTART_MASTER_GDT	0x39000
#define VSTART_MASTER_LDT	0x97000
#define VSTART_MASTER_TSS	0x96000
#define VSTART_SYSENTER_TOP	0x95200
#define VSTART_EXCEPTION_TOP	0xab000

#define BOOTPT_PHYS		0x06178000UL
#define BOOTPT_VA		(LIXNU_BOOTKC_HIGH_ALIAS | BOOTPT_PHYS)
#define BOOTPT_LEAVES		500
#define BOOTPT_PDS		4
#define BOOTPT_NEXT_FREE	(BOOTPT_PHYS + LIXNU_BOOTKC_BOOTPT_BYTES)
#define BOOTPT_LEAF_ENTRIES	((BOOTPT_PHYS + 0x1fa000UL) / PAGE_SIZE)
#define BOOTPT_PHYSMAP_PDPT	0x1fa000UL
#define BOOTPT_PML4		0x1f9000UL
#define BOOTPT_HIB_PDPT		0x200000UL
#define PHYSMAP_GIB		5
#define HIB_TEXT_PAGES		5
#define HIB_PAGES		176
#define HIB_ROOT_SLOT		493
#define PHYSMAP_ROOT_SLOT	509

/* Undo the stack frame established by the unchanged vstart prologue. */
#define VSTART_RETURN_BYTES \
	0x48, 0x83, 0xc4, 0x58, \
	0x5b, 0x41, 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3

/* movabs $0xffffff8000000000,%rax; or %rax,%rbx; nop padding. */
static const u8 map_boot_args[] __initconst = {
	0x48, 0xb8, 0x00, 0x00, 0x00, 0x00, 0x80, 0xff, 0xff, 0xff,
	0x48, 0x09, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
};
static const u8 skip_call[] __initconst = { 0x90, 0x90, 0x90, 0x90, 0x90 };
/* Save the fileset header in vstart's local, then jump to its adjustment call. */
static const u8 skip_rebase[] __initconst = {
	0x48, 0x89, 0x5d, 0xd0, 0xe9, 0x1c, 0x01, 0x00, 0x00,
};
/*
 * The BSP never takes the AP branch. In that space, translate the owned
 * page-table PA before tail-calling the original early bzero.
 */
static const u8 zero_alias[] __initconst = {
	0x48, 0xb8, 0x00, 0x00, 0x00, 0x00, 0x80, 0xff, 0xff, 0xff,
	0x48, 0x09, 0xc7, 0xe9, 0x48, 0xa7, 0xc3, 0xff,
};
static const u8 zero_calls[][5] __initconst = {
	{ 0xe8, 0x76, 0xfd, 0xff, 0xff },
	{ 0xe8, 0x53, 0xfd, 0xff, 0xff },
	{ 0xe8, 0x2c, 0xfd, 0xff, 0xff },
	{ 0xe8, 0x09, 0xfd, 0xff, 0xff },
	{ 0xe8, 0x05, 0xfa, 0xff, 0xff },
	{ 0xe8, 0xcf, 0xf9, 0xff, 0xff },
	{ 0xe8, 0x74, 0xf3, 0xff, 0xff },
	{ 0xe8, 0x4f, 0xf3, 0xff, 0xff },
	{ 0xe8, 0xfa, 0xf1, 0xff, 0xff },
};
static const u8 call_seed[] __initconst = { 0xe8, 0xcf, 0xfb, 0xff, 0xff };
static const u8 return_seed[] __initconst = { 0xb8, 0, 0, 0, 0, 0xc3 };
/* Send the four unsupported BSP entry branches to the test's zero return. */
static const u8 reject_fileset[][6] __initconst = {
	{ 0x0f, 0x82, 0x50, 0xff, 0xff, 0xff },
	{ 0x0f, 0x84, 0x46, 0xff, 0xff, 0xff },
	{ 0x0f, 0x84, 0x36, 0xff, 0xff, 0xff },
	{ 0x0f, 0x89, 0x25, 0xff, 0xff, 0xff },
};
/* Jump over the native CR3 tail during the preparation/audit pass. */
static const u8 save_physmaps[] __initconst = {
	0xe9, 0x6e, 0xf5, 0xff, 0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
};
/* Original physmap stores with RIP displacements adjusted for the test stub. */
static const u8 save_and_return[] __initconst = {
	0x48, 0x89, 0x05, 0xcb, 0x78, 0xeb, 0x00,
	0x48, 0x89, 0x1d, 0x2c, 0x8d, 0xd1, 0x00,
	0xb8, 0x01, 0x00, 0x00, 0x00,
	VSTART_RETURN_BYTES
};
static const u8 return_before_cpu_desc_load[] __initconst = { 0xc3 };
/* Capture and unwind the original i386_init frame after early startup. */
static const u8 return_from_i386_init[] __initconst = {
	0x49, 0x89, 0xea, /* mov %rbp,%r10 */
	0x48, 0x83, 0xc4, 0x30, 0x5b, 0x41, 0x5e, 0x5d, 0xc3,
};
/* Jump over the optional trace that reads the Intel performance MSRs. */
static const u8 skip_perf_trace[] __initconst = { 0xe9, 0x2a, 0, 0, 0 };
/* Read the projected end pointer for both the initial and loop bounds. */
static const u8 dispatch_bounded_end[] __initconst = { 0x4c, 0x8b, 0x2d, 0x25, 0xe4, 0x73, 0xff };
/* Return after the last callback and before publishing phase completion. */
static const u8 return_after_startup_dispatch[] __initconst = { 0xeb, 0x32 };
static const u8 return_from_xnu_stack[] __initconst = { 0x41, 0xff, 0xe5 }; /* jmp *%r13 */
static const u8 sysenter_wrmsr[] __initconst = { 0x0f, 0x30 };
static const u8 sysenter_nop[] __initconst = { 0x66, 0x90 };
static const unsigned int sysenter_writes[] __initconst = {
	0x3bac74, /* IA32_SYSENTER_CS */
	0x3bacae, /* IA32_SYSENTER_EIP */
	0x3baccb, /* IA32_SYSENTER_ESP */
};
static const u8 return_missing_fileset[] __initconst = {
	0x31, 0xc0, /* xor %eax,%eax */
	VSTART_RETURN_BYTES
};

static const struct {
	unsigned int offset;
	const u8 *bytes;
	size_t size;
} vstart_edits[] __initconst = {
	{ VSTART_FIRST_LIDT, map_boot_args, sizeof(map_boot_args) },
	{ VSTART_SERIAL_CALL, skip_call, sizeof(skip_call) },
	{ VSTART_AFTER_HEADER, skip_rebase, sizeof(skip_rebase) },
	{ VSTART_AP_PATH, zero_alias, sizeof(zero_alias) },
	{ 0x3c6a62, reject_fileset[0], sizeof(reject_fileset[0]) },
	{ 0x3c6a6c, reject_fileset[1], sizeof(reject_fileset[1]) },
	{ 0x3c6a7c, reject_fileset[2], sizeof(reject_fileset[2]) },
	{ 0x3c6a8d, reject_fileset[3], sizeof(reject_fileset[3]) },
	{ 0x3c6c2b, zero_calls[0], sizeof(zero_calls[0]) },
	{ 0x3c6c4e, zero_calls[1], sizeof(zero_calls[1]) },
	{ 0x3c6c75, zero_calls[2], sizeof(zero_calls[2]) },
	{ 0x3c6c98, zero_calls[3], sizeof(zero_calls[3]) },
	{ 0x3c6f9c, zero_calls[4], sizeof(zero_calls[4]) },
	{ 0x3c6fd2, zero_calls[5], sizeof(zero_calls[5]) },
	{ 0x3c762d, zero_calls[6], sizeof(zero_calls[6]) },
	{ 0x3c7652, zero_calls[7], sizeof(zero_calls[7]) },
	{ 0x3c77a7, zero_calls[8], sizeof(zero_calls[8]) },
	{ 0x3c6dfc, call_seed, sizeof(call_seed) },
	{ VSTART_SAVE_PHYSMAPS, save_physmaps, sizeof(save_physmaps) },
	{ VSTART_SAVE_STUB, save_and_return, sizeof(save_and_return) },
	{ VSTART_STOP_CPU_DESC, return_before_cpu_desc_load, sizeof(return_before_cpu_desc_load) },
	{ VSTART_STOP_I386_INIT, return_from_i386_init, sizeof(return_from_i386_init) },
	{ VSTART_PERF_TRACE, skip_perf_trace, sizeof(skip_perf_trace) },
	{ VSTART_MCA_CALL, skip_call, sizeof(skip_call) },
	{ VSTART_STOP_DISPATCH, return_after_startup_dispatch, sizeof(return_after_startup_dispatch) },
	{ VSTART_DISPATCH_LIMIT, dispatch_bounded_end, sizeof(dispatch_bounded_end) },
	{ VSTART_WRAPPER_RETURN, return_from_xnu_stack, sizeof(return_from_xnu_stack) },
	{ VSTART_TSC_PRINT, skip_call, sizeof(skip_call) },
	{ VSTART_NO_FILESET, return_missing_fileset, sizeof(return_missing_fileset) },
};

struct boot_idt_gate {
	u64 low;
	u64 high;
};

struct vstart_fileset {
	u64 header;
	u64 slide;
	u64 base;
	u64 nonlink_end;
};

struct vstart_platform_state {
	u8 clocks_and_pe[0x178];
	u8 adt[0x20];
	u8 debug_flags[4];
	u8 cpu_factor[4];
	u8 page_tables[0x78];
	u64 physmap_base;
	u64 physmap_max;
};

struct boot_vmm_info {
	char vendor[16];
	u32 family;
	u32 bus_khz;
	u32 tsc_khz;
	u64 applepv_features;
	u64 kvm_features;
};

struct boot_bus_clock {
	u64 scale;
	u64 inverse;
	u64 granularity;
	u64 bus_to_tsc;
	u64 hz;
};

struct boot_nanotime {
	u64 tsc_base;
	u64 ns_base;
	u32 scale;
	u32 shift;
	u32 generation;
};

struct boot_trace_record {
	u64 timestamp;
	u8 args[32];
	u64 arg5;
	u32 debugid;
	u32 cpu;
	u64 reserved;
};

struct boot_startup_entry {
	u32 subsystem;
	u32 rank;
	u64 handler;
	u64 argument;
};

struct boot_tunable {
	u64 name;
	u64 destination;
	u32 size;
	u8 is_bool;
	u8 is_string;
	u8 reserved[2];
};

struct boot_dispatch {
	struct boot_startup_entry entries[VSTART_DISPATCH_COUNT];
	struct boot_tunable tunables[VSTART_TUNABLE_COUNT];
};

static struct boot_startup_entry startup_scratch[VSTART_STARTUP_BYTES /
						 sizeof(struct boot_startup_entry)] __initdata;

/* The write set of the original vstart tail and cpu_desc_init BSP branch. */
static struct bsp_snapshot {
	u64 cpu0;
	u64 cpu_self;
	u64 boot_stack_top;
	u64 init_global;
	u32 early_boot;
	u64 startup_cursor;
	u64 timeout_state[2];
	u32 traced_phase;
	u64 cpuid_features;
	u8 cpuid_cache[VSTART_VMM_INFO - VSTART_CPUID_CACHE];
	struct boot_vmm_info vmm;
	struct boot_bus_clock bus_clock;
	u64 tsc_clock[3];
	u64 tsc_scale;
	u64 tsc_inverse;
	struct boot_nanotime nanotime;
	u64 clock_copies[4];
	u8 master_ptr[0x20];
	u8 cpu[0x70];
	u64 ncpus_lock;
	u8 gdt[0x38];
	u8 tss[0x10];
	struct boot_idt_gate idt[PAGE_SIZE / sizeof(struct boot_idt_gate)];
	u8 boot_stack[VSTART_BOOT_STACK_BYTES];
} saved_bsp __initdata;

#define BSP_WRITE(image_offset, field) \
	{ image_offset, offsetof(struct bsp_snapshot, field), sizeof_field(struct bsp_snapshot, field) }

static const struct {
	unsigned int image_offset;
	unsigned int snapshot_offset;
	unsigned int size;
} bsp_writes[] __initconst = {
	BSP_WRITE(VSTART_CPU0_PTR, cpu0),
	BSP_WRITE(VSTART_MASTER_CPU, cpu_self),
	BSP_WRITE(VSTART_MASTER_CPU + 0x40, boot_stack_top),
	BSP_WRITE(VSTART_INIT_GLOBAL, init_global),
	BSP_WRITE(VSTART_EARLY_BOOT, early_boot),
	BSP_WRITE(VSTART_STARTUP_CURSOR, startup_cursor),
	BSP_WRITE(VSTART_TIMEOUT_STATE, timeout_state),
	BSP_WRITE(VSTART_TRACED_PHASE, traced_phase),
	BSP_WRITE(VSTART_CPUID_FEATURES, cpuid_features),
	BSP_WRITE(VSTART_CPUID_CACHE, cpuid_cache),
	BSP_WRITE(VSTART_VMM_INFO, vmm),
	BSP_WRITE(VSTART_BUS_CLOCK, bus_clock),
	BSP_WRITE(VSTART_TSC_CLOCK, tsc_clock),
	BSP_WRITE(VSTART_TSC_SCALE, tsc_scale),
	BSP_WRITE(VSTART_TSC_INVERSE, tsc_inverse),
	BSP_WRITE(VSTART_NANOTIME, nanotime),
	BSP_WRITE(VSTART_CLOCK_COPIES, clock_copies),
	BSP_WRITE(VSTART_MASTER_PTR, master_ptr),
	BSP_WRITE(VSTART_MASTER_CPU + 0x250, cpu),
	BSP_WRITE(VSTART_NCPUS_LOCK, ncpus_lock),
	BSP_WRITE(VSTART_MASTER_GDT + 0x30, gdt),
	BSP_WRITE(VSTART_MASTER_TSS + 0x24, tss),
	BSP_WRITE(VSTART_HIB_VECTORS, idt),
	BSP_WRITE(VSTART_EXCEPTION_TOP - VSTART_BOOT_STACK_BYTES, boot_stack),
};

bool __init lixnu_bootkc_adjusted_digest_matches(const u8 *image, size_t size)
{
	static const u8 expected[SHA256_DIGEST_SIZE] __initconst = {
		0x11, 0x1e, 0x35, 0xb9, 0xf8, 0x48, 0x2d, 0xef,
		0x8a, 0x68, 0x5a, 0xe0, 0xbf, 0x88, 0xee, 0xb7,
		0x0a, 0xd0, 0x1e, 0xc9, 0xb7, 0x99, 0x0b, 0x61,
		0xf5, 0x05, 0x79, 0xdc, 0xe9, 0x47, 0xee, 0x2f,
	};
	u8 digest[SHA256_DIGEST_SIZE];

	sha256(image, size, digest);
	return !memcmp(digest, expected, sizeof(digest));
}

int __init lixnu_bootkc_prepare_vstart(u8 *mapped, const u8 *source)
{
	u64 *desc = (void *)(mapped + VSTART_HIB_DESC);
	u64 *vectors = (void *)(mapped + VSTART_HIB_VECTORS);
	u64 *entry = (void *)(mapped + VSTART_HIB_ENTRY_POINTERS);
	u64 *startup = (void *)(mapped + VSTART_STARTUP_POINTER);
	u64 *bounds = (void *)(mapped + VSTART_BOOTSTRAP_BOUNDS);
	u64 *static_if = (void *)(mapped + VSTART_STATIC_IF_HOOK);
	u64 *phase_name = (void *)(mapped + VSTART_TUNABLES_NAME_SLOT);
	const struct boot_startup_entry *timeout = (void *)(mapped + VSTART_TIMEOUT_RECORD);
	const unsigned long unslid = VSTART_IMAGE_VA - VSTART_SLIDE;
	unsigned int i;

	BUILD_BUG_ON(sizeof(map_boot_args) != 0x3c6a2b - VSTART_FIRST_LIDT);
	BUILD_BUG_ON(VSTART_AP_PATH + sizeof(zero_alias) != VSTART_NO_FILESET);
	BUILD_BUG_ON(sizeof(startup_scratch) != VSTART_STARTUP_BYTES);
	/* The caller has verified the complete original and rebased digests. */
	if ((unsigned long)mapped != VSTART_IMAGE_VA)
		return -ERANGE;
	for (i = 0; i < ARRAY_SIZE(vstart_edits); i++) {
		unsigned int offset = vstart_edits[i].offset;

		if (memcmp(mapped + offset, source + offset, vstart_edits[i].size))
			return -EBADMSG;
	}
	if (memcmp(mapped + VSTART_SEED_STUB, source + VSTART_SEED_STUB, sizeof(return_seed)) ||
	    memcmp(desc, source + VSTART_HIB_DESC, 64) ||
	    memcmp(vectors, source + VSTART_HIB_VECTORS, PAGE_SIZE))
		return -EBADMSG;
	for (i = 0; i < PAGE_SIZE / sizeof(*vectors); i += 2)
		if (vectors[i] < VSTART_UNSLID_HIB ||
		    vectors[i] - VSTART_UNSLID_HIB >= HIB_TEXT_PAGES * PAGE_SIZE)
			return -ENOEXEC;
	if (desc[1] < VSTART_UNSLID_HIB || desc[1] - VSTART_UNSLID_HIB >= HIB_TEXT_PAGES * PAGE_SIZE ||
	    desc[3] < VSTART_UNSLID_HIB || desc[3] - VSTART_UNSLID_HIB >= HIB_TEXT_PAGES * PAGE_SIZE)
		return -ENOEXEC;
	if (entry[0] != VSTART_UNSLID_HIB + VSTART_HIB_SYSCALL ||
	    entry[1] != VSTART_UNSLID_HIB + VSTART_HIB_SYSENTER)
		return -ENOEXEC;
	if (*startup != VSTART_IMAGE_VA - VSTART_SLIDE + VSTART_STARTUP_TABLE ||
	    memcmp(mapped + VSTART_STARTUP_TABLE, source + VSTART_STARTUP_TABLE, VSTART_STARTUP_BYTES))
		return -EBADMSG;
	if (bounds[0] != unslid + VSTART_STARTUP_END ||
	    bounds[1] != unslid + VSTART_STATIC_IF_HOOK + sizeof(*static_if) ||
	    bounds[3] != unslid + VSTART_STATIC_IF_SITES ||
	    *static_if != unslid + VSTART_STATIC_IF_ENTRY ||
	    *phase_name != unslid + VSTART_TUNABLES_NAME ||
	    timeout->subsystem != 1 || timeout->rank || timeout->argument ||
	    timeout->handler != unslid + VSTART_TIMEOUT_ENTRY)
		return -EBADMSG;
	if (memcmp(mapped + VSTART_BOOT_CPU_ID, source + VSTART_BOOT_CPU_ID, sizeof(u32)) ||
	    memcmp(mapped + VSTART_TRACE_CONTROL, source + VSTART_TRACE_CONTROL, 3 * sizeof(u32)) ||
	    memcmp(mapped + VSTART_TRACE_BUFFER, source + VSTART_TRACE_BUFFER,
		   VSTART_TRACE_COUNT * sizeof(struct boot_trace_record)) ||
	    memcmp(mapped + VSTART_STARTUP_PHASE, source + VSTART_STARTUP_PHASE, sizeof(u32)) ||
	    get_unaligned_le64(mapped + VSTART_OSLOG_SIZE) != 8192 ||
	    memcmp(mapped + VSTART_OSLOG_SIZE, source + VSTART_OSLOG_SIZE, sizeof(u64)))
		return -EBADMSG;
	for (i = 0; i < ARRAY_SIZE(sysenter_writes); i++)
		if (memcmp(mapped + sysenter_writes[i], sysenter_wrmsr, sizeof(sysenter_wrmsr)))
			return -EBADMSG;

	for (i = 0; i < ARRAY_SIZE(vstart_edits); i++)
		memcpy(mapped + vstart_edits[i].offset, vstart_edits[i].bytes, vstart_edits[i].size);
	memcpy(mapped + VSTART_SEED_STUB, return_seed, sizeof(return_seed));
	put_unaligned_le16(get_random_u16(), mapped + VSTART_SEED_STUB + 1);
	/* The staged HIB descriptor targets are still unslid. */
	for (i = 0; i < PAGE_SIZE / sizeof(*vectors); i += 2)
		vectors[i] += VSTART_SLIDE;
	desc[1] += VSTART_SLIDE;
	desc[3] += VSTART_SLIDE;
	entry[0] += VSTART_SLIDE;
	entry[1] += VSTART_SLIDE;
	*startup += VSTART_SLIDE;
	bounds[0] = VSTART_IMAGE_VA + VSTART_BOUNDED_RECORD + sizeof_field(struct boot_dispatch, entries);
	bounds[1] += VSTART_SLIDE;
	bounds[3] += VSTART_SLIDE;
	*static_if += VSTART_SLIDE;
	*phase_name += VSTART_SLIDE;
	/* The native Intel SYSENTER setup writes long-mode addresses. */
	if (boot_cpu_data.x86_vendor == X86_VENDOR_AMD)
		for (i = 0; i < ARRAY_SIZE(sysenter_writes); i++)
			memcpy(mapped + sysenter_writes[i], sysenter_nop, sizeof(sysenter_nop));
	return 0;
}

void __init lixnu_bootkc_restore_vstart(u8 *direct, const u8 *source)
{
	unsigned int i;

	/* The image's executable alias is gone and the direct alias is writable. */
	for (i = 0; i < ARRAY_SIZE(vstart_edits); i++) {
		unsigned int offset = vstart_edits[i].offset;

		memcpy(direct + offset, source + offset, vstart_edits[i].size);
	}
	memcpy(direct + VSTART_SEED_STUB, source + VSTART_SEED_STUB, sizeof(return_seed));
	memcpy(direct + VSTART_HIB_DESC, source + VSTART_HIB_DESC, 64);
	memcpy(direct + VSTART_HIB_VECTORS, source + VSTART_HIB_VECTORS, PAGE_SIZE);
	memcpy(direct + VSTART_HIB_ENTRY_POINTERS, source + VSTART_HIB_ENTRY_POINTERS, 2 * sizeof(u64));
	memcpy(direct + VSTART_BOOTSTRAP_BOUNDS, source + VSTART_BOOTSTRAP_BOUNDS, 4 * sizeof(u64));
	memcpy(direct + VSTART_STATIC_IF_HOOK, source + VSTART_STATIC_IF_HOOK, sizeof(u64));
	memcpy(direct + VSTART_TUNABLES_NAME_SLOT, source + VSTART_TUNABLES_NAME_SLOT, sizeof(u64));
	memcpy(direct + VSTART_STARTUP_TABLE, source + VSTART_STARTUP_TABLE, VSTART_STARTUP_BYTES);
	memcpy(direct + VSTART_STARTUP_PHASE, source + VSTART_STARTUP_PHASE, sizeof(u32));
	memcpy(direct + VSTART_OSLOG_SIZE, source + VSTART_OSLOG_SIZE, sizeof(u64));
	memcpy(direct + VSTART_BOOT_CPU_ID, source + VSTART_BOOT_CPU_ID, sizeof(u32));
	memcpy(direct + VSTART_TRACE_CONTROL, source + VSTART_TRACE_CONTROL, 3 * sizeof(u32));
	memcpy(direct + VSTART_TRACE_BUFFER, source + VSTART_TRACE_BUFFER,
	       VSTART_TRACE_COUNT * sizeof(struct boot_trace_record));
	for (i = 0; i < ARRAY_SIZE(sysenter_writes); i++)
		memcpy(direct + sysenter_writes[i], source + sysenter_writes[i], sizeof(sysenter_wrmsr));
}

static bool __init vstart_page_access(unsigned long address, unsigned long access)
{
	const unsigned long mask = _PAGE_PRESENT | _PAGE_USER | _PAGE_RW | _PAGE_NX;
	unsigned int level;
	pte_t *pte = lookup_address(address, &level);
	unsigned long flags = pte ? pte_val(*pte) & mask : 0;

	if (!pte || level != PG_LEVEL_4K || flags != access) {
		pr_info("LIXNU_BOOTKC_VSTART_ACCESS_REFUSED address=%#lx flags=%#lx expected=%#lx\n",
			address, flags, access);
		return false;
	}
	return true;
}

static bool __init vstart_range_access(unsigned long start, size_t size, unsigned long access)
{
	unsigned long page;

	for (page = start & PAGE_MASK; page < start + size; page += PAGE_SIZE)
		if (!vstart_page_access(page, access))
			return false;
	return true;
}

static bool __init gate_matches(const struct boot_idt_gate *input,
			       const struct boot_idt_gate *output)
{
	u64 handler = input->low, attrs = input->high;
	u64 type = (attrs >> 24) & 0x1e;
	u64 low;

	if (!type)
		return !output->low && !output->high;
	if (type != 0x0e)
		return false;
	low = (handler & 0xffff) | ((attrs & 0xffff) << 16) |
	      ((attrs & 0x700000) << 12) | ((attrs & 0xff000000) << 16) |
	      ((handler & 0xffff0000) << 32);
	return output->low == low && output->high == handler >> 32;
}

static bool __init boot_tables_match(unsigned int physmap_slot)
{
	const u64 *entries = (const void *)BOOTPT_VA;
	const unsigned long count = PAGE_SIZE / sizeof(*entries);
	const unsigned long pd_start = BOOTPT_PHYS + BOOTPT_LEAVES * PAGE_SIZE;
	const unsigned long pdpt_start = pd_start + BOOTPT_PDS * PAGE_SIZE;
	unsigned long i;

	for (i = 0; i < BOOTPT_LEAVES * count; i++)
		if (entries[i] != (i < BOOTPT_LEAF_ENTRIES ? (i * PAGE_SIZE) | 3 : 0))
			return false;
	entries += BOOTPT_LEAVES * count;
	for (i = 0; i < BOOTPT_PDS * count; i++)
		if (entries[i] != (i < BOOTPT_LEAVES ? (BOOTPT_PHYS + i * PAGE_SIZE) | 3 : 0))
			return false;
	entries += BOOTPT_PDS * count;
	for (i = 0; i < count; i++) {
		u64 root = 0;

		if (i == count - 1)
			root = pdpt_start | 3;
		else if (i == physmap_slot)
			root = (BOOTPT_PHYS + BOOTPT_PHYSMAP_PDPT) | _PAGE_NX | 3;
		else if (i == HIB_ROOT_SLOT)
			root = (BOOTPT_PHYS + BOOTPT_HIB_PDPT) | 0x23;
		if (entries[i] != (i < BOOTPT_PDS ? (pd_start + i * PAGE_SIZE) | 3 : 0) ||
		    entries[count + i] != root)
			return false;
	}
	return true;
}

static bool __init physmap_tables_match(unsigned int low, unsigned int high)
{
	const u64 *pdpt = (const void *)(BOOTPT_VA + BOOTPT_PHYSMAP_PDPT);
	const u64 *hib = (const void *)(BOOTPT_VA + BOOTPT_HIB_PDPT);
	const unsigned long pdpt_pa = BOOTPT_PHYS + BOOTPT_PHYSMAP_PDPT;
	const unsigned long hib_pa = BOOTPT_PHYS + BOOTPT_HIB_PDPT;
	const unsigned long count = PAGE_SIZE / sizeof(*pdpt);
	unsigned int i;

	for (i = 0; i < count; i++) {
		u64 pd = i >= low && i < low + PHYSMAP_GIB ?
			(pdpt_pa + (i - low + 1) * PAGE_SIZE) | _PAGE_NX | 3 : 0;
		u64 hib_page = i < HIB_PAGES ?
			(0x02100000UL + i * PAGE_SIZE) |
			(i < HIB_TEXT_PAGES ? 1 : _PAGE_NX | 3) : 0;

		if (pdpt[i] != pd ||
		    hib[i] != (i == high ? (hib_pa + PAGE_SIZE) | 3 : 0) ||
		    hib[count + i] != (i == 0 ? (hib_pa + 2 * PAGE_SIZE) | 0x23 : 0) ||
		    hib[2 * count + i] != hib_page) {
			pr_info("LIXNU_BOOTKC_PHYSMAP_TABLE_REFUSED index=%u pdpt=%#llx hib_pdpt=%#llx hib_pd=%#llx hib_pt=%#llx\n",
				i, pdpt[i], hib[i], hib[count + i], hib[2 * count + i]);
			return false;
		}
	}
	pdpt += count;
	for (i = 0; i < PHYSMAP_GIB * count; i++)
		if (pdpt[i] != (((u64)i * SZ_2M) | _PAGE_NX | 0x83)) {
			pr_info("LIXNU_BOOTKC_PHYSMAP_LEAF_REFUSED index=%u value=%#llx\n", i, pdpt[i]);
			return false;
		}
	return true;
}

static bool __init hib_vectors_match(unsigned long image, u64 hib_base)
{
	const u64 *desc = (const void *)(image + VSTART_HIB_DESC);
	const u64 *vectors = (const void *)(image + VSTART_HIB_VECTORS);
	unsigned int i;

	if (desc[1] != hib_base + 0x2800 || desc[3] != hib_base + 0x2a50)
		return false;
	for (i = 0; i < PAGE_SIZE / sizeof(*vectors); i += 2)
		if (vectors[i] < hib_base || vectors[i] - hib_base >= HIB_TEXT_PAGES * PAGE_SIZE)
			return false;
	return true;
}

static void __init snapshot_bsp(unsigned long image, bool restore)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(bsp_writes); i++) {
		void *guest = (void *)(image + bsp_writes[i].image_offset);
		void *saved = (u8 *)&saved_bsp + bsp_writes[i].snapshot_offset;
		unsigned int size = bsp_writes[i].size;

		if (restore)
			memcpy(guest, saved, size);
		else
			memcpy(saved, guest, size);
	}
}

static bool __init bsp_descriptor_matches(const u64 *desc, u64 base, u8 access, u16 limit)
{
	u64 low = (base & 0xffffff) << 16 | (base & 0xff000000) << 32 |
		  (u64)access << 40 | limit;

	return desc[0] == low && desc[1] == base >> 32;
}

static bool __init bsp_descriptors_match(unsigned long image, u64 hib_base)
{
	const struct boot_idt_gate *idt = (void *)(image + VSTART_HIB_VECTORS);
	const u8 *cpu = (void *)(image + VSTART_MASTER_CPU);
	const u64 *gdt = (void *)(image + VSTART_MASTER_GDT);
	const u8 *tss = (void *)(image + VSTART_MASTER_TSS);
	static const struct {
		unsigned int alias_field;
		unsigned int base_field;
		unsigned int target;
	} pairs[] __initconst = {
		{ 0x268, 0x270, VSTART_MASTER_TSS },
		/* GDT and IDT pointers each follow a packed 16-bit limit. */
		{ 0x27a, 0x284, VSTART_MASTER_GDT },
		{ 0x28e, 0x298, VSTART_HIB_VECTORS },
		{ 0x2a0, 0x2a8, VSTART_MASTER_LDT },
		{ 0x2b0, 0x2b8, VSTART_SYSENTER_TOP },
	};
	bool lock_ok, ist_ok, gdt_ok;
	unsigned int i;

	lock_ok = get_unaligned_le64(cpu + 0x250) == image + VSTART_NCPUS_MUTEX;
	ist_ok = get_unaligned_le64(tss + 0x24) == image + VSTART_EXCEPTION_TOP - 0x40 &&
		 get_unaligned_le64(tss + 0x2c) == image + VSTART_EXCEPTION_TOP;
	gdt_ok = bsp_descriptor_matches(gdt + 6, hib_base + VSTART_MASTER_LDT, 0x82, 0x17) &&
		 bsp_descriptor_matches(gdt + 8, hib_base + VSTART_MASTER_TSS, 0x89, 0x67) &&
		 bsp_descriptor_matches(gdt + 11, hib_base + VSTART_MASTER_LDT, 0x82, 0x17);
	if (!lock_ok || !ist_ok || !gdt_ok) {
		pr_info("LIXNU_BOOTKC_BSP_REFUSED lock=%u ist=%u gdt=%u\n", lock_ok, ist_ok, gdt_ok);
		return false;
	}

	for (i = 0; i < ARRAY_SIZE(pairs); i++) {
		if (get_unaligned_le64(cpu + pairs[i].alias_field) != hib_base + pairs[i].target ||
		    get_unaligned_le64(cpu + pairs[i].base_field) != image + pairs[i].target) {
			pr_info("LIXNU_BOOTKC_BSP_REFUSED cpu_field=%#x\n", pairs[i].alias_field);
			return false;
		}
	}
	for (i = 0; i < PAGE_SIZE / sizeof(*idt); i++) {
		if (!gate_matches(&saved_bsp.idt[i], &idt[i])) {
			pr_info("LIXNU_BOOTKC_BSP_REFUSED idt_vector=%u\n", i);
			return false;
		}
	}
	return true;
}

static int __init prepare_clock_input(unsigned long image, struct boot_vmm_info *vmm)
{
	u32 eax, ebx, ecx, edx;
	u64 lapic_khz = (u64)READ_ONCE(lapic_timer_period) * HZ / 1000;
	u64 *cpuid_cache = (void *)(image + VSTART_CPUID_CACHE);
	u64 *vmm_cache = (void *)(image + VSTART_VMM_CACHE);

	static_assert(offsetof(struct boot_vmm_info, bus_khz) == 0x14);
	static_assert(offsetof(struct boot_vmm_info, tsc_khz) == 0x18);
	static_assert(sizeof(struct boot_vmm_info) == 0x30);
	if (READ_ONCE(*cpuid_cache) || READ_ONCE(*vmm_cache) ||
	    READ_ONCE(*(const u64 *)(image + VSTART_COMMPAGE_CLOCK)))
		return -EBADMSG;
	if (!READ_ONCE(tsc_khz) || !lapic_khz || lapic_khz > U32_MAX)
		return -ERANGE;

	cpuid(0x40000000, &eax, &ebx, &ecx, &edx);
	if (eax < 0x40000000 || eax >= 0x50000000)
		return -EOPNOTSUPP;
	put_unaligned_le32(ebx, vmm->vendor);
	put_unaligned_le32(ecx, vmm->vendor + 4);
	put_unaligned_le32(edx, vmm->vendor + 8);
	cpuid(1, &eax, &ebx, &ecx, &edx);
	if (!(ecx & BIT(31)))
		return -EOPNOTSUPP;

	vmm->bus_khz = lapic_khz;
	vmm->tsc_khz = READ_ONCE(tsc_khz);
	WRITE_ONCE(*(u64 *)(image + VSTART_CPUID_FEATURES), ((u64)ecx << 32) | edx);
	WRITE_ONCE(*(u8 *)(image + VSTART_CPUID_READY), 1);
	WRITE_ONCE(*cpuid_cache, image + VSTART_CPUID_INFO);
	memcpy((void *)(image + VSTART_VMM_INFO), vmm, sizeof(*vmm));
	WRITE_ONCE(*vmm_cache, image + VSTART_VMM_INFO);
	return 0;
}

static bool __init bsp_clock_matches(unsigned long image, const struct boot_vmm_info *vmm,
				     u64 tsc_start, u64 tsc_end)
{
	const struct boot_bus_clock *bus = (void *)(image + VSTART_BUS_CLOCK);
	const struct boot_nanotime *nt = (void *)(image + VSTART_NANOTIME);
	const u64 *tsc = (void *)(image + VSTART_TSC_CLOCK);
	const u64 *copies = (void *)(image + VSTART_CLOCK_COPIES);
	const u64 ns_q32 = (u64)NSEC_PER_SEC << 32;
	u64 tsc_hz = (u64)vmm->tsc_khz * 1000;
	u64 bus_hz = (u64)vmm->bus_khz * 1000;
	u64 tsc_scale = div64_u64(ns_q32, tsc_hz);
	u64 bus_scale = div64_u64(ns_q32, bus_hz);
	u64 tsc_inverse = div64_u64(U64_MAX, tsc_scale);
	u64 scaled_tsc = tsc_hz;
	u32 generation = saved_bsp.nanotime.generation + 1;
	u32 shift = 0;

	static_assert(offsetof(struct boot_nanotime, generation) == 0x18);
	if (tsc_hz <= 0x3b9bd2d8) {
		do {
			scaled_tsc <<= 1;
			shift++;
		} while (scaled_tsc < 2 * 0x1dcde96d);
	}
	return bus->hz == bus_hz && bus->scale == bus_scale &&
	       bus->inverse == div64_u64(U64_MAX, bus_scale) &&
	       bus->granularity == div64_u64(tsc_hz, bus_hz) &&
	       bus->bus_to_tsc == mul_u64_u64_shr(bus_scale, tsc_inverse, 32) &&
	       tsc[0] == tsc_hz && tsc[2] != 0 &&
	       READ_ONCE(*(const u64 *)(image + VSTART_TSC_SCALE)) == tsc_scale &&
	       READ_ONCE(*(const u64 *)(image + VSTART_TSC_INVERSE)) == tsc_inverse &&
	       nt->generation == (generation ?: 1) && nt->shift == shift &&
	       nt->scale == (u32)div64_u64(ns_q32, scaled_tsc) &&
	       nt->tsc_base >= tsc_start && nt->tsc_base <= tsc_end &&
	       nt->ns_base == 0 && copies[2] == nt->tsc_base && copies[3] == nt->ns_base;
}

static bool __init startup_is_ordered(const struct boot_startup_entry *entries)
{
	unsigned int i;

	for (i = 1; i < ARRAY_SIZE(startup_scratch); i++) {
		const struct boot_startup_entry *prev = &entries[i - 1];
		const struct boot_startup_entry *next = &entries[i];

		if (prev->subsystem > next->subsystem ||
		    (prev->subsystem == next->subsystem && prev->rank > next->rank))
			return false;
	}
	return true;
}

static int __init startup_entry_bytes_cmp(const void *left, const void *right)
{
	return memcmp(left, right, sizeof(struct boot_startup_entry));
}

static void __init startup_entry_digest(const struct boot_startup_entry *entries, u8 *digest)
{
	/* Native qsort may reorder ties, so compare a canonical copy of every full record. */
	memcpy(startup_scratch, entries, sizeof(startup_scratch));
	sort(startup_scratch, ARRAY_SIZE(startup_scratch), sizeof(startup_scratch[0]),
	     startup_entry_bytes_cmp, NULL);
	sha256((const u8 *)startup_scratch, sizeof(startup_scratch), digest);
}

static bool __init bootstrap_trace_matches(unsigned long image)
{
	static const char first[32] __initconst = "i386_init";
	static const char second[32] __initconst = "kernel_startup_bootstrap";
	static const char third[32] __initconst = "tunables";
	const struct boot_trace_record *records = (void *)(image + VSTART_TRACE_BUFFER);
	const u32 *control = (void *)(image + VSTART_TRACE_CONTROL);

	BUILD_BUG_ON(sizeof(*records) != 64);
	return READ_ONCE(control[1]) == VSTART_TRACE_COUNT && records[0].debugid == 0x07020010 &&
	       records[1].debugid == 0x07020010 && records[2].debugid == 0x07020010 &&
	       records[0].timestamp &&
	       records[1].timestamp > records[0].timestamp &&
	       records[2].timestamp > records[1].timestamp &&
	       !memcmp(records[0].args, first, sizeof(first)) &&
	       !memcmp(records[1].args, second, sizeof(second)) &&
	       !memcmp(records[2].args, third, sizeof(third));
}

static bool __init startup_dispatch_matches(unsigned long image)
{
	const u64 *timeout = (void *)(image + VSTART_TIMEOUT_STATE);

	return READ_ONCE(*(const u64 *)(image + VSTART_STARTUP_CURSOR)) ==
	       image + VSTART_BOUNDED_RECORD + sizeof_field(struct boot_dispatch, entries) &&
	       READ_ONCE(*(const u32 *)(image + VSTART_STARTUP_PHASE)) == 0 &&
	       READ_ONCE(*(const u32 *)(image + VSTART_TRACED_PHASE)) == 1 &&
	       READ_ONCE(timeout[0]) == 5000 && READ_ONCE(timeout[1]) == 5000000 &&
	       READ_ONCE(*(const u64 *)(image + VSTART_OSLOG_SIZE)) == 16384;
}

static int __init prepare_startup_dispatch(unsigned long image, struct boot_dispatch *dispatch)
{
	const unsigned long unslid = image - VSTART_SLIDE;
	const struct boot_startup_entry *startup = (void *)(image + VSTART_STARTUP_TABLE);
	const struct boot_startup_entry *timeout = (void *)(image + VSTART_TIMEOUT_RECORD);
	unsigned int i, count = 0;
	bool oslog_found = false;

	BUILD_BUG_ON(sizeof(struct boot_tunable) != 24);
	BUILD_BUG_ON(sizeof(*dispatch) > VSTART_BOOT_STACK_BYTES - SZ_4K);
	dispatch->entries[0] = *timeout;
	dispatch->entries[0].handler += VSTART_SLIDE;
	for (i = 0; i < ARRAY_SIZE(startup_scratch); i++) {
		const struct boot_startup_entry *entry = &startup[i];
		const struct boot_tunable *spec;
		const char *name;

		if (entry->subsystem != 1 || entry->rank || entry->handler != unslid + VSTART_TUNABLE_ENTRY)
			continue;
		if (count >= ARRAY_SIZE(dispatch->tunables) ||
		    entry->argument < unslid + VSTART_TUNABLE_FIRST ||
		    entry->argument > unslid + VSTART_TUNABLE_END - sizeof(*spec))
			return -EBADMSG;
		spec = (void *)(entry->argument + VSTART_SLIDE);
		if (spec->name < unslid + VSTART_TUNABLE_NAMES || spec->name >= unslid + VSTART_TUNABLE_END ||
		    !spec->size || spec->size > 256 ||
		    spec->destination < unslid || spec->destination > unslid + VSTART_IMAGE_BYTES - spec->size)
			return -EBADMSG;
		name = (void *)(spec->name + VSTART_SLIDE);
		if (!memchr(name, 0, unslid + VSTART_TUNABLE_END - spec->name) ||
		    !strcmp(name, "nomt_core") || !strcmp(name, "-nomt_core"))
			return -EBADMSG;
		if (!strcmp(name, "oslog_stream_size")) {
			if (oslog_found || spec->destination != unslid + VSTART_OSLOG_SIZE ||
			    spec->size != sizeof(u64) || spec->is_bool || spec->is_string)
				return -EBADMSG;
			oslog_found = true;
		}
		dispatch->tunables[count] = *spec;
		dispatch->tunables[count].name += VSTART_SLIDE;
		dispatch->tunables[count].destination += VSTART_SLIDE;
		dispatch->entries[count + 1] = *entry;
		dispatch->entries[count + 1].handler += VSTART_SLIDE;
		dispatch->entries[count + 1].argument = (unsigned long)&dispatch->tunables[count];
		count++;
	}
	return count == VSTART_TUNABLE_COUNT && oslog_found ? 0 : -EBADMSG;
}

static int __init activate_bsp(unsigned long root, unsigned long hib)
{
	const unsigned long image = VSTART_IMAGE_VA;
	const u64 *gdt = (void *)(image + VSTART_MASTER_GDT);
	const u64 *first_avail = (void *)(image + VSTART_FIRST_AVAIL);
	const u64 *entry = (void *)(image + VSTART_HIB_ENTRY_POINTERS);
	const struct boot_startup_entry *startup = (void *)(image + VSTART_STARTUP_TABLE);
	struct boot_dispatch *selected = (void *)(image + VSTART_BOUNDED_RECORD);
	const u64 *bounds = (void *)(image + VSTART_BOOTSTRAP_BOUNDS);
	u64 *cursor = (void *)(image + VSTART_STARTUP_CURSOR);
	const u32 *trace_control = (void *)(image + VSTART_TRACE_CONTROL);
	const u8 *sysenter = boot_cpu_data.x86_vendor == X86_VENDOR_AMD ? sysenter_nop : sysenter_wrmsr;
	const struct lixnu_bootkc_bsp bsp = {
		.cpu = image + VSTART_MASTER_CPU,
		.desc_load = image + VSTART_CPU_DESC_LOAD,
		.syscall_init = image + VSTART_CPU_SYSCALL_INIT,
		.gdt = hib + VSTART_MASTER_GDT,
		.idt = hib + VSTART_HIB_VECTORS,
		.syscall_ip = hib + VSTART_HIB_SYSCALL,
		.sysenter_ip = hib + VSTART_HIB_SYSENTER,
		.sysenter_sp = hib + VSTART_SYSENTER_TOP,
		.boot_exit = image + VSTART_BSP_EXIT,
		.boot_stack = image + VSTART_EXCEPTION_TOP,
	};
	struct boot_vmm_info vmm = {};
	u8 original_entries[SHA256_DIGEST_SIZE], sorted_entries[SHA256_DIGEST_SIZE];
	u64 tsc_start, tsc_end;
	unsigned int i;
	int err;

	if (READ_ONCE(*first_avail) != BOOTPT_NEXT_FREE || !bsp_descriptors_match(image, hib))
		return -EBADMSG;
	if (entry[0] != image + VSTART_HIB_SYSCALL || entry[1] != image + VSTART_HIB_SYSENTER)
		return -EBADMSG;
	if (READ_ONCE(*(const u64 *)(image + VSTART_STARTUP_POINTER)) != (unsigned long)startup ||
	    trace_control[0] || trace_control[1] ||
	    READ_ONCE(*(const u32 *)(image + VSTART_BOOT_CPU_ID)) || startup_is_ordered(startup))
		return -EBADMSG;
	if (READ_ONCE(*cursor) != (unsigned long)startup - VSTART_SLIDE ||
	    bounds[0] != (unsigned long)selected + sizeof(selected->entries) ||
	    bounds[1] != image + VSTART_STATIC_IF_HOOK + sizeof(u64) ||
	    bounds[3] != image + VSTART_STATIC_IF_SITES ||
	    READ_ONCE(*(const u64 *)(image + VSTART_STATIC_IF_HOOK)) != image + VSTART_STATIC_IF_ENTRY ||
	    READ_ONCE(*(const u64 *)(image + VSTART_TUNABLES_NAME_SLOT)) != image + VSTART_TUNABLES_NAME)
		return -EBADMSG;
	startup_entry_digest(startup, original_entries);
	err = prepare_startup_dispatch(image, selected);
	if (err)
		return err;
	WRITE_ONCE(*cursor, (unsigned long)selected);
	for (i = 0; i < ARRAY_SIZE(sysenter_writes); i++)
		if (memcmp((void *)(image + sysenter_writes[i]), sysenter, sizeof(sysenter_wrmsr)))
			return -EBADMSG;
	err = prepare_clock_input(image, &vmm);
	if (err)
		return err;
	tsc_start = rdtsc_ordered();
	err = lixnu_bootkc_activate_bsp(root, &bsp);
	tsc_end = rdtsc_ordered();
	if (err)
		return err;
	/* LTR writes back the busy TSS type through the guest's GDT alias. */
	if (!bsp_descriptor_matches(gdt + 8, hib + VSTART_MASTER_TSS, 0x8b, 0x67))
		return -EBADMSG;
	if (READ_ONCE(*(const u32 *)(image + VSTART_EARLY_BOOT)) ||
	    READ_ONCE(*(const u64 *)(image + VSTART_INIT_GLOBAL)) ||
	    READ_ONCE(*(const u32 *)(bsp.boot_stack - VSTART_INIT_STACK_LOCAL)))
		return -EBADMSG;
	if (!bsp_clock_matches(image, &vmm, tsc_start, tsc_end)) {
		pr_info("LIXNU_BOOTKC_CLOCKS_REFUSED tsc_khz=%u lapic_khz=%u\n",
			vmm.tsc_khz, vmm.bus_khz);
		return -EBADMSG;
	}
	startup_entry_digest(startup, sorted_entries);
	if (!bootstrap_trace_matches(image) || !startup_is_ordered(startup) ||
	    memcmp(original_entries, sorted_entries, SHA256_DIGEST_SIZE))
		return -EBADMSG;
	if (!startup_dispatch_matches(image))
		return -EBADMSG;
	pr_info("LIXNU_BOOTKC_CLOCKS tsc_khz=%u lapic_khz=%u nanotime=verified\n",
		vmm.tsc_khz, vmm.bus_khz);
	pr_info("LIXNU_BOOTKC_STARTUP entry=%#lx records=%zu order=verified permutation=verified trace=verified\n",
		image + VSTART_STARTUP_BOOTSTRAP, ARRAY_SIZE(startup_scratch));
	pr_info("LIXNU_BOOTKC_DISPATCH entry=%#lx records=%u oslog_stream_size=16384 cursor=advanced phase=pending\n",
		image + VSTART_DISPATCH, VSTART_DISPATCH_COUNT);
	return 0;
}

static int __init resume_bsp(unsigned long image, phys_addr_t args, u64 physmap, u64 hib,
			     u64 args_word, u64 *first_avail, u64 *observed_first_avail)
{
	u64 *cpu0 = (void *)(image + VSTART_CPU0_PTR);
	u64 *master = (void *)(image + VSTART_MASTER_PTR);
	u64 *self = (void *)(image + VSTART_MASTER_CPU);
	u64 *stack_top = (void *)(image + VSTART_MASTER_CPU + 0x40);
	const u64 *hib_bounds = (void *)(image + VSTART_HIB_BOUNDS);
	u64 master_cpu = image + VSTART_MASTER_CPU;
	u64 boot_stack = image + VSTART_EXCEPTION_TOP;
	unsigned int i;
	int err;

	if (!vstart_page_access(image + VSTART_CPU_DESC_INIT, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_CPU_DESC_LOAD, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_CPU_SYSCALL_INIT, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_BSP_EXIT, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_INIT_WRAPPER, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_I386_INIT, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_TSC_INIT, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_RTCLOCK_INIT, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_STARTUP_BOOTSTRAP, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_DISPATCH, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_TIMEOUT_ENTRY, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_TUNABLE_ENTRY, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_STATIC_IF_ENTRY, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_STARTUP_PHASE, _PAGE_PRESENT | _PAGE_NX) ||
	    !vstart_page_access(image + VSTART_OSLOG_SIZE, _PAGE_PRESENT | _PAGE_NX) ||
	    !vstart_range_access(image + VSTART_TUNABLE_NAMES, VSTART_TUNABLE_END - VSTART_TUNABLE_NAMES,
				 _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access(image + VSTART_BOOT_CPU_ID, _PAGE_PRESENT | _PAGE_NX) ||
	    !vstart_page_access(image + VSTART_TRACE_CONTROL, _PAGE_PRESENT | _PAGE_NX) ||
	    !vstart_page_access(image + VSTART_TRACE_BUFFER, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_range_access(image + VSTART_STARTUP_TABLE, VSTART_STARTUP_BYTES,
				 _PAGE_PRESENT | _PAGE_RW | _PAGE_NX))
		return -EACCES;
	for (i = 0; i < ARRAY_SIZE(bsp_writes); i++)
		if (!vstart_range_access(image + bsp_writes[i].image_offset, bsp_writes[i].size,
					 _PAGE_PRESENT | _PAGE_RW | _PAGE_NX))
			return -EACCES;
	if (READ_ONCE(*cpu0) != master_cpu - VSTART_SLIDE ||
	    READ_ONCE(*master) != *cpu0 || READ_ONCE(*self) != *cpu0 ||
	    READ_ONCE(*stack_top) != boot_stack - VSTART_SLIDE ||
	    READ_ONCE(*(const u32 *)(image + VSTART_EARLY_BOOT)) != 1 ||
	    get_unaligned_le32((void *)(master_cpu + 0x20)) ||
	    get_unaligned_le64((void *)(master_cpu + 0x250)) ||
	    hib_bounds[0] != hib || hib_bounds[1] != hib + HIB_PAGES * PAGE_SIZE ||
	    hib_bounds[2] != hib - image)
		return -EBADMSG;

	snapshot_bsp(image, false);
	/* Header adjustment leaves these bootstrap and GS self pointers unslid. */
	WRITE_ONCE(*cpu0, master_cpu);
	WRITE_ONCE(*master, master_cpu);
	WRITE_ONCE(*self, master_cpu);
	WRITE_ONCE(*stack_top, boot_stack);
	WRITE_ONCE(*(u32 *)(boot_stack - VSTART_INIT_STACK_LOCAL), U32_MAX);
	err = lixnu_bootkc_load_cr3(BOOTPT_PHYS + BOOTPT_PML4, physmap + args,
				   hib, hib + HIB_PAGES * PAGE_SIZE, args_word,
				   get_unaligned_le64((void *)image), image + VSTART_RESUME_CR3,
				   activate_bsp);
	*observed_first_avail = READ_ONCE(*first_avail);
	snapshot_bsp(image, true);
	return err;
}

static bool __init adt_matches(unsigned long image, const struct xnu_x86_boot_args *view)
{
	int (*lookup)(void *, const char *, void **) = (void *)(image + 0xa669b0);
	int (*get_property)(void *, const char *, const void **, u32 *) = (void *)(image + 0xa66d40);
	const u64 *adt = (void *)(image + VSTART_ADT_STATE);
	const void *name = NULL;
	void *root = NULL;
	u32 size = 0;

	return adt[0] == (LIXNU_BOOTKC_HIGH_ALIAS | view->deviceTreeP) &&
	       adt[1] == view->deviceTreeLength && adt[2] == adt[0] + adt[1] &&
	       lookup(NULL, "/", &root) == 1 && (unsigned long)root == adt[0] &&
	       get_property(root, "name", &name, &size) == 1 &&
	       name == (void *)(adt[0] + 44) && size == 2 && !memcmp(name, "/", 2);
}

int __init lixnu_bootkc_invoke_vstart(phys_addr_t args, unsigned long image)
{
	u32 (*vstart_prefix)(phys_addr_t) = (void *)(image + VSTART_ENTRY);
	const struct xnu_x86_boot_args *view = (void *)(LIXNU_BOOTKC_HIGH_ALIAS | args);
	struct boot_idt_gate *idt = (void *)(image + VSTART_BOOT_IDT);
	u64 *boot_args_slot = (void *)(image + VSTART_BOOT_ARGS_SLOT);
	u64 *physfree = (void *)(image + VSTART_PHYSFREE);
	u64 *kc_header = (void *)(image + VSTART_KC_HEADER_SLOT);
	u64 *kc_slide = (void *)(image + VSTART_KC_SLIDE_SLOT);
	u64 *kc_base = (void *)(image + VSTART_KC_BASE_SLOT);
	u64 *kc_nonlink_end = (void *)(image + VSTART_KC_NONLINK_END);
	u64 *physmap_base = (void *)(image + VSTART_PHYSMAP_BASE);
	u64 *physmap_max = (void *)(image + VSTART_PHYSMAP_MAX);
	const u64 *idle_pml4 = (void *)(image + VSTART_PT_GLOBALS);
	u64 *first_avail = (void *)(image + VSTART_FIRST_AVAIL);
	struct boot_idt_gate saved[VSTART_BSP_GATES];
	struct vstart_fileset saved_kc;
	struct vstart_platform_state saved_platform;
	u64 saved_args, expected_header, expected_physmap, expected_hib;
	unsigned int low, high;
	u32 returned;
	u64 observed_first_avail = 0;
	unsigned int i;
	int err = 0;

	BUILD_BUG_ON(offsetof(struct xnu_x86_boot_args, kaddr) != 0x438);
	BUILD_BUG_ON(offsetof(struct xnu_x86_boot_args, ksize) != 0x43c);
	BUILD_BUG_ON(offsetof(struct xnu_x86_boot_args, KC_hdrs_vaddr) != 0x4e8);
	if (IS_ENABLED(CONFIG_X86_KERNEL_IBT) || IS_ENABLED(CONFIG_CFI_CLANG))
		return -EOPNOTSUPP;
	if (image != VSTART_IMAGE_VA || args != 0x02000000 ||
	    !vstart_page_access(image + VSTART_ENTRY, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_FIX_DESC, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_FIX_DESC_END, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_BOOT_IDTR, _PAGE_PRESENT | _PAGE_NX) ||
	    !vstart_page_access(image + VSTART_KERNEL_HEADER, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access(image + VSTART_KC_SETTER, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_KC_KIND_MAP, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_OUTER_HEADER, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access(image + VSTART_OUTER_COMMANDS_END, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access((unsigned long)view, _PAGE_PRESENT | _PAGE_NX) ||
	    !vstart_page_access((unsigned long)idt, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access((unsigned long)boot_args_slot, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access((unsigned long)physfree, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access((unsigned long)kc_header, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access((unsigned long)kc_slide, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access((unsigned long)kc_base, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    !vstart_page_access((unsigned long)kc_nonlink_end, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX))
		return -EACCES;
	for (i = 0; i < ARRAY_SIZE(vstart_edits); i++)
		if (memcmp((void *)(image + vstart_edits[i].offset), vstart_edits[i].bytes,
			   vstart_edits[i].size))
			return -EBADMSG;
	if (READ_ONCE(*(const u8 *)(image + VSTART_SEED_STUB)) != return_seed[0] ||
	    memcmp((void *)(image + VSTART_SEED_STUB + 3), return_seed + 3, 3))
		return -EBADMSG;
	low = READ_ONCE(*(const u8 *)(image + VSTART_SEED_STUB + 1));
	high = READ_ONCE(*(const u8 *)(image + VSTART_SEED_STUB + 2));
	expected_physmap = 0xffff800000000000UL | ((u64)PHYSMAP_ROOT_SLOT << 39) | ((u64)low << 30);
	expected_hib = 0xffff800000000000UL | ((u64)HIB_ROOT_SLOT << 39) | ((u64)high << 30);
	expected_header = image + VSTART_OUTER_HEADER;
	if (view->Version != 2 || !view->Revision ||
	    strcmp(view->CommandLine, "-nomt_core oslog_stream_size=16384") ||
	    READ_ONCE(*first_avail) != 0 ||
	    view->KC_hdrs_vaddr != (expected_header & ~LIXNU_BOOTKC_HIGH_ALIAS) ||
	    view->PhysicalMemorySize != SZ_128M ||
	    READ_ONCE(*(const u64 *)(image + VSTART_KC_KIND_MAP)) != 0)
		return -ENOEXEC;
	if (PAGE_ALIGN((u64)view->kaddr + view->ksize) != BOOTPT_PHYS)
		return -ERANGE;

	memcpy(saved, idt, sizeof(saved));
	memcpy(saved_platform.clocks_and_pe, (void *)(image + VSTART_PE_STATE),
	       sizeof(saved_platform.clocks_and_pe));
	memcpy(saved_platform.adt, (void *)(image + VSTART_ADT_STATE), sizeof(saved_platform.adt));
	memcpy(saved_platform.debug_flags, (void *)(image + VSTART_DEBUG_FLAGS),
	       sizeof(saved_platform.debug_flags));
	memcpy(saved_platform.cpu_factor, (void *)(image + VSTART_CPU_FACTOR),
	       sizeof(saved_platform.cpu_factor));
	memcpy(saved_platform.page_tables, (void *)(image + VSTART_PT_GLOBALS),
	       sizeof(saved_platform.page_tables));
	saved_platform.physmap_base = READ_ONCE(*physmap_base);
	saved_platform.physmap_max = READ_ONCE(*physmap_max);
	saved_args = READ_ONCE(*boot_args_slot);
	saved_kc.header = READ_ONCE(*kc_header);
	saved_kc.slide = READ_ONCE(*kc_slide);
	saved_kc.base = READ_ONCE(*kc_base);
	saved_kc.nonlink_end = READ_ONCE(*kc_nonlink_end);
	returned = vstart_prefix(args);
	if (returned != 1 ||
	    READ_ONCE(*kc_header) != expected_header || READ_ONCE(*kc_slide) != view->kslide ||
	    READ_ONCE(*kc_base) != image ||
	    READ_ONCE(*kc_nonlink_end) != 0xffffff8005401000UL ||
	    READ_ONCE(*boot_args_slot) != (unsigned long)view ||
	    READ_ONCE(*physfree) != BOOTPT_NEXT_FREE || !memcmp(idt, saved, sizeof(saved)))
		err = -EIO;
	if (err)
		pr_info("LIXNU_BOOTKC_VSTART_REFUSED return=%u header=%#llx slide=%#llx base=%#llx nonlink_end=%#llx args=%#llx physfree=%#llx\n",
			returned, READ_ONCE(*kc_header), READ_ONCE(*kc_slide), READ_ONCE(*kc_base),
			READ_ONCE(*kc_nonlink_end), READ_ONCE(*boot_args_slot), READ_ONCE(*physfree));
	for (i = 0; !err && i < ARRAY_SIZE(saved); i++)
		if (!gate_matches(&saved[i], &idt[i]))
			err = -EBADMSG;
	if (!err) {
		bool adt_ok = adt_matches(image, view);
		bool tables_ok = boot_tables_match(PHYSMAP_ROOT_SLOT);
		bool physmap_ok = READ_ONCE(*physmap_base) == expected_physmap &&
				  READ_ONCE(*physmap_max) == expected_physmap + (u64)PHYSMAP_GIB * SZ_1G &&
				  physmap_tables_match(low, high);
		bool hib_ok = hib_vectors_match(image, expected_hib);

		if (!adt_ok || !tables_ok || !physmap_ok || !hib_ok) {
			pr_info("LIXNU_BOOTKC_PHYSMAP_REFUSED adt=%u tables=%u physmap=%u hib=%u base=%#llx max=%#llx\n",
				adt_ok, tables_ok, physmap_ok, hib_ok,
				READ_ONCE(*physmap_base), READ_ONCE(*physmap_max));
			err = -EBADMSG;
		}
	}
	if (!err && READ_ONCE(*idle_pml4) != (BOOTPT_VA + BOOTPT_PML4))
		err = -EBADMSG;
	if (!err)
		err = resume_bsp(image, args, expected_physmap, expected_hib,
				 get_unaligned_le64(view), first_avail, &observed_first_avail);
	memcpy(idt, saved, sizeof(saved));
	memcpy((void *)(image + VSTART_PE_STATE), saved_platform.clocks_and_pe,
	       sizeof(saved_platform.clocks_and_pe));
	memcpy((void *)(image + VSTART_ADT_STATE), saved_platform.adt, sizeof(saved_platform.adt));
	memcpy((void *)(image + VSTART_DEBUG_FLAGS), saved_platform.debug_flags,
	       sizeof(saved_platform.debug_flags));
	memcpy((void *)(image + VSTART_CPU_FACTOR), saved_platform.cpu_factor,
	       sizeof(saved_platform.cpu_factor));
	memcpy((void *)(image + VSTART_PT_GLOBALS), saved_platform.page_tables,
	       sizeof(saved_platform.page_tables));
	WRITE_ONCE(*physmap_base, saved_platform.physmap_base);
	WRITE_ONCE(*physmap_max, saved_platform.physmap_max);
	WRITE_ONCE(*boot_args_slot, saved_args);
	WRITE_ONCE(*kc_header, saved_kc.header);
	WRITE_ONCE(*kc_slide, saved_kc.slide);
	WRITE_ONCE(*kc_base, saved_kc.base);
	WRITE_ONCE(*kc_nonlink_end, saved_kc.nonlink_end);
	if (!err)
		pr_info("LIXNU_BOOTKC_PHYSMAP adt=verified pages=%lu leaves=%lu next_free=%#lx physmap=%#llx hib=%#llx seed=%02x%02x checkpoint=before_cr3\n",
			LIXNU_BOOTKC_BOOTPT_BYTES / PAGE_SIZE, BOOTPT_LEAF_ENTRIES,
			BOOTPT_NEXT_FREE, expected_physmap, expected_hib, high, low);
	if (!err)
		pr_info("LIXNU_BOOTKC_VSTART_RESUMED entry=%#lx first_avail=%#llx bsp_descriptors=verified checkpoint=%#lx\n",
			image + VSTART_RESUME_CR3, observed_first_avail, image + VSTART_STOP_CPU_DESC);
	if (!err)
		pr_info("LIXNU_BOOTKC_DESC_ACTIVE entry=%#lx idt_gdt_ldt_tr=verified gs_bases=verified tss_busy=verified linux=restored\n",
			image + VSTART_CPU_DESC_LOAD);
	if (!err)
		pr_info("LIXNU_BOOTKC_SYSCALL_MSRS entry=%#lx syscall=verified sysenter=%s linux=restored\n",
			image + VSTART_CPU_SYSCALL_INIT,
			boot_cpu_data.x86_vendor == X86_VENDOR_AMD ? "preserved" : "verified");
	if (!err)
		pr_info("LIXNU_BOOTKC_I386_INIT entry=%#lx stack=%#lx early_boot=cleared checkpoint=%#lx linux=restored\n",
			image + VSTART_I386_INIT, image + VSTART_EXCEPTION_TOP, image + VSTART_STOP_I386_INIT);
	return err;
}

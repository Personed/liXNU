/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Userspace harness for the pinned, patched XNU table builders.  Test-only
 * adapters map the synthetic physical reservation at the same low address,
 * and replace only privileged/platform effects.  This does not execute XNU.
 */
#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "boot.pinned.h"
#include "x86_64_boot_layout.h"
#include "x86_64_boot_memory_map.h"
#include "x86_64_boot_ptd.h"
#include "x86_64_page_table_audit.h"

typedef uint64_t pt_entry_t;
typedef uint64_t pd_entry_t;
typedef uint64_t pdpt_entry_t;
typedef uint64_t pml4_entry_t;
typedef uint64_t vm_offset_t;
typedef int boolean_t;

typedef struct {
	vm_offset_t vmaddr;
	uint64_t vmsize;
} kernel_segment_command_t;

typedef struct {
	vm_offset_t addr;
	uint64_t size;
} kernel_section_t;

typedef struct {
	uintptr_t unused;
} cpu_data_t;

enum x86_cpuid_register { eax, ebx, ecx, edx };

#include <i386/linux_hosted_boot_memory.h>

/* Constants below are checked against the hash-pinned pmap.h by the extractor. */
#define PAGE_SIZE 4096ULL
#define PAGE_SHIFT 12ULL
#define PAGE_MASK (PAGE_SIZE - 1)
#define __improbable(condition) (condition)
#define PTE_PER_PAGE 512
#define NKPT 500
#define NPGPTD 4ULL
#define NPDPG (PAGE_SIZE / sizeof(pd_entry_t))
#define NPDPTPG (PAGE_SIZE / sizeof(pdpt_entry_t))
#define PML4SHIFT 39
#define PDPTSHIFT 30
#define PDPTMASK ((1ULL << PDPTSHIFT) - 1)
#define NBPD (1ULL << 21)
#define NBPDPT (1ULL << PDPTSHIFT)
#define LOW_4GB_MASK 0x00000000ffffffffULL
#define VM_MIN_KERNEL_ADDRESS 0ULL /* identity-window adapter for userspace */
#define ID_MAP_VTOP(x) ((void *)(uintptr_t)(((uint64_t)(uintptr_t)(x)) & LOW_4GB_MASK))
#define INTEL_PTE_VALID 0x00000001ULL
#define INTEL_PTE_WRITE 0x00000002ULL
#define INTEL_PTE_REF 0x00000020ULL
#define INTEL_PTE_PS 0x00000080ULL
#define INTEL_PTE_NX (1ULL << 63)
#define PG_FRAME 0x000ffffffffff000ULL
#define KERNEL_PML4_INDEX 511
#define KERNEL_KEXTS_INDEX 510
#define KERNEL_PHYSMAP_PML4_COUNT_MAX 14
#define KERNEL_DBLMAP_PML4_INDEX 493
#define KERNEL_PHYSMAP_PML4_COUNT kernPhysPML4EntryCount
#define GB (1ULL << 30)
#define K64_MAXMEM (2048ULL * GB)
#define DEVELOPMENT 1
#define DEBUG 0
#define VSTART_PHYSMAP_INIT 1
#define VSTART_SET_CR3 2
#define LDTSZ 16
#define LDTSZ_MIN 1
#define KVADDR(pmi, pdpi, pdi, pti) \
	(((uint64_t)-1 << 47) | ((uint64_t)(pmi) << PML4SHIFT) | \
	 ((uint64_t)(pdpi) << PDPTSHIFT) | ((uint64_t)(pdi) << 21) | \
	 ((uint64_t)(pti) << PAGE_SHIFT))
#define round_page_64(value) (((uint64_t)(value) + PAGE_MASK) & ~PAGE_MASK)
#define CPUID_EXTFEATURE_XD (1U << 20)
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define DBG(...) ((void)0)
#define kprintf(...) ((void)0)
#define postcode(value) ((void)(value))
#define DBLMAP(value) (value)
#define bzero hosted_bzero

_Static_assert(sizeof(pt_entry_t) == 8, "pinned x86_64 PTE width");
_Static_assert(NPDPG == PTE_PER_PAGE, "pinned L2 entry count");
_Static_assert(NPDPTPG == PTE_PER_PAGE, "pinned L3 entry count");
_Static_assert(K64_MAXMEM == (2ULL << 40), "pinned XNU K64_MAXMEM must be 2 TiB");
_Static_assert(sizeof(boot_args) == sizeof(struct xnu_x86_boot_args), "pinned boot_args size");
_Static_assert(kBootArgsVersion == XNU_X86_BOOT_ARGS_VERSION, "pinned boot_args version");
_Static_assert(kBootArgsRevision0 == XNU_X86_BOOT_ARGS_REVISION, "pinned boot_args revision");
_Static_assert(sizeof(EfiMemoryRange) == sizeof(struct xnu_x86_efi_memory_range), "pinned EFI descriptor size");
#define CHECK_BOOT_OFFSET(field) \
	_Static_assert(offsetof(boot_args, field) == offsetof(struct xnu_x86_boot_args, field), \
	    "pinned boot_args offset for " #field)
CHECK_BOOT_OFFSET(Revision);
CHECK_BOOT_OFFSET(Version);
CHECK_BOOT_OFFSET(MemoryMap);
CHECK_BOOT_OFFSET(MemoryMapSize);
CHECK_BOOT_OFFSET(MemoryMapDescriptorSize);
CHECK_BOOT_OFFSET(MemoryMapDescriptorVersion);
CHECK_BOOT_OFFSET(deviceTreeP);
CHECK_BOOT_OFFSET(deviceTreeLength);
CHECK_BOOT_OFFSET(kaddr);
CHECK_BOOT_OFFSET(ksize);
CHECK_BOOT_OFFSET(bootMemStart);
CHECK_BOOT_OFFSET(bootMemSize);
CHECK_BOOT_OFFSET(PhysicalMemorySize);
CHECK_BOOT_OFFSET(KC_hdrs_vaddr);

static struct linux_hosted_boot_memory linux_hosted_memory;
static boot_args *kernelBootArgs;
static char *physfree;
static pt_entry_t *KPTphys;
static pt_entry_t *IdlePTD;
static pt_entry_t *IdlePDPT;
static pt_entry_t *IdlePML4;
static int kernPhysPML4Index;
static int kernPhysPML4EntryCount;
static uint64_t physmap_base;
static uint64_t physmap_max;
static bool ptov_probe_enabled;
static uint64_t ptov_probe_start;
static uint64_t ptov_probe_end;

static kernel_segment_command_t test_hib_segment;
static kernel_section_t test_hib_text;
static kernel_segment_command_t *hdescseg;
static pt_entry_t *dblmapL3;
static unsigned int dblallocs;
static uint64_t dblmap_base;
static uint64_t dblmap_max;
static uint64_t dblmap_dist;
static uint64_t idt64_hndl_table0[7];
static uintptr_t kernel_stack_mask;
static cpu_data_t cpshadows[1];
static cpu_data_t scdatas[1];
static char _mh_execute_header;

static void bzero(void *destination, size_t bytes);
static void panic(const char *format, ...) __attribute__((noreturn));
static void do_cpuid(uint32_t leaf, uint32_t reg[4]);
static uint64_t early_random(void);
static void idt64_remap(void);
static void set_cr3_raw(uintptr_t value);
static kernel_segment_command_t *getsegbynamefromheader(void *header, const char *name);
static kernel_section_t *getsectbynamefromheader(void *header, const char *segment, const char *section);
static boolean_t linux_hosted_phys_contains(uint64_t pa, uint64_t bytes);
void doublemap_init(uint8_t randL3);

#include "xnu-owned-idle-pmap-functions.h"

#define ARENA_SIZE (64ULL * 1024 * 1024)
#define MAX_ARENA_SIZE (1ULL * 1024 * 1024 * 1024 + 16ULL * 1024 * 1024)
#define IMAGE_PREFIX_SIZE (4ULL * 1024 * 1024)
#define TEST_PHYSICAL_MEMORY (128ULL * 1024 * 1024)
#define TEST_HIB_SIZE (5ULL * 1024 * 1024)
#define TEST_HIB_TEXT_OFFSET (1ULL * 1024 * 1024)
#define TEST_HIB_TEXT_SIZE (1ULL * 1024 * 1024)
/* Pinned osfmk/mach/i386/vm_param.h, non-KASAN INTSTACK_SIZE. */
#define TEST_BOOT_STACK_SIZE (4 * PAGE_SIZE)
/* 506 fixed, 6 physmap, and 5 __HIB table pages in the composed profile. */
#define REV0_BOOTSTRAP_BYTES (517ULL * PAGE_SIZE)
/* ceil((2 TiB + 4 GiB MMIO + 3 GiB test offset) / 512 GiB per PML4). */
#define TEST_MAX_PHYS_PML4_ENTRIES 5

static unsigned char *arena;
static uintptr_t arena_start;
static size_t zero_calls;
static uintptr_t initial_mapped_end;
static unsigned int idt_remap_calls;
static unsigned int cr3_load_calls;
static uintptr_t captured_cr3;
static uint64_t random_value;
static jmp_buf panic_target;
static bool panic_armed;
static char panic_message[256];

static boolean_t
linux_hosted_phys_contains(uint64_t pa, uint64_t bytes)
{
	if (linux_hosted_boot_contains(&linux_hosted_memory, pa, bytes)) {
		return true;
	}
	/* Isolate the generated physmap_max guard at its boundary in this fixture. */
	return ptov_probe_enabled && bytes && pa >= ptov_probe_start && pa < ptov_probe_end &&
	       bytes <= ptov_probe_end - pa;
}

static void
fail(const char *message)
{
	fprintf(stderr, "FAIL: %s\n", message);
	exit(1);
}

static void
check(bool condition, const char *message)
{
	if (!condition) {
		fail(message);
	}
}

static bool
address_in_reservation(uintptr_t address, size_t bytes)
{
	return linux_hosted_boot_contains(&linux_hosted_memory, address, bytes);
}

static void
bzero(void *destination, size_t bytes)
{
	uintptr_t address = (uintptr_t)destination;
	check(bytes != 0 && (bytes & PAGE_MASK) == 0, "XNU allocator requested a non-page extent");
	check(address_in_reservation(address, bytes), "XNU allocator zeroed outside the owned reservation");
	if (zero_calls == 3) {
		initial_mapped_end = address + bytes;
	}
	zero_calls++;
	memset(destination, 0, bytes);
}

static void
panic(const char *format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	(void)vsnprintf(panic_message, sizeof(panic_message), format, arguments);
	va_end(arguments);
	if (panic_armed) {
		longjmp(panic_target, 1);
	}
	fprintf(stderr, "unexpected XNU panic: %s\n", panic_message);
	abort();
}

static void
do_cpuid(uint32_t leaf, uint32_t reg[4])
{
	memset(reg, 0, 4 * sizeof(*reg));
	if (leaf == 0x80000000U) {
		reg[0] = 0x80000001U;
	} else if (leaf == 0x80000001U) {
		reg[3] = CPUID_EXTFEATURE_XD;
	}
}

static uint64_t
early_random(void)
{
	return random_value;
}

static void
idt64_remap(void)
{
	idt_remap_calls++;
}

static void
set_cr3_raw(uintptr_t value)
{
	cr3_load_calls++;
	captured_cr3 = value;
}

static kernel_segment_command_t *
getsegbynamefromheader(void *header, const char *name)
{
	(void)header;
	check(strcmp(name, "__HIB") == 0, "unexpected segment requested by XNU");
	return &test_hib_segment;
}

static kernel_section_t *
getsectbynamefromheader(void *header, const char *segment, const char *section)
{
	(void)header;
	check(strcmp(segment, "__HIB") == 0 && strcmp(section, "__text") == 0,
	    "unexpected section requested by XNU");
	return &test_hib_text;
}

static void
reserve_test_arena(void)
{
	static const uintptr_t candidates[] = {
		0x20000000ULL,
		0x30000000ULL,
		0x38000000ULL,
	};
	for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
		void *requested = (void *)candidates[i];
		void *mapped = mmap(requested, MAX_ARENA_SIZE, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
		if (mapped != MAP_FAILED) {
			if ((uintptr_t)mapped != candidates[i]) {
				(void)munmap(mapped, MAX_ARENA_SIZE);
				continue;
			}
			arena = mapped;
			arena_start = candidates[i];
			return;
		}
	}
	fail("could not reserve an unused low virtual range for the synthetic physical arena");
}

static void
reset_case(uint64_t reservation_size, uint64_t hib_address, uint64_t hib_size)
{
	memset(arena, 0, ARENA_SIZE);
	check(linux_hosted_boot_memory_init(&linux_hosted_memory, arena_start, reservation_size),
	    "test reservation did not satisfy the pinned boot-memory contract");
	kernelBootArgs = (boot_args *)(uintptr_t)(arena_start + PAGE_SIZE);
	kernelBootArgs->PhysicalMemorySize = TEST_PHYSICAL_MEMORY;
	physfree = (char *)(uintptr_t)(arena_start + IMAGE_PREFIX_SIZE);
	zero_calls = 0;
	initial_mapped_end = 0;
	idt_remap_calls = 0;
	cr3_load_calls = 0;
	captured_cr3 = 0;
	panic_message[0] = '\0';
	ptov_probe_enabled = false;
	ptov_probe_start = 0;
	ptov_probe_end = 0;
	random_value = 0x0503ULL; /* physmap L3 entropy 3; __HIB L3 index 5 */
	hdescseg = NULL;
	dblmapL3 = NULL;
	dblallocs = 0;
	dblmap_base = 0;
	dblmap_max = 0;
	dblmap_dist = 0;
	memset(idt64_hndl_table0, 0, sizeof(idt64_hndl_table0));
	test_hib_segment.vmaddr = hib_address;
	test_hib_segment.vmsize = hib_size;
	test_hib_text.addr = hib_address + TEST_HIB_TEXT_OFFSET;
	test_hib_text.size = TEST_HIB_TEXT_SIZE;
}

static bool
run_idle_expect_panic(void)
{
	panic_armed = true;
	if (setjmp(panic_target) == 0) {
		Idle_PTs_init();
		panic_armed = false;
		return false;
	}
	panic_armed = false;
	return true;
}

static uintptr_t
entry_address(pt_entry_t entry)
{
	return (uintptr_t)(entry & PG_FRAME);
}

static pt_entry_t *
table_from_entry(pt_entry_t entry, const char *what)
{
	uintptr_t address = entry_address(entry);
	check((entry & INTEL_PTE_VALID) != 0, what);
	check((entry & INTEL_PTE_PS) == 0,
	    "page-table link is marked as a large-page leaf");
	check(address_in_reservation(address, PAGE_SIZE), "page-table link points outside the reservation");
	return (pt_entry_t *)address;
}

static void
verify_kernel_alias(void)
{
	uintptr_t first = arena_start >> PAGE_SHIFT;
	uintptr_t limit = initial_mapped_end >> PAGE_SHIFT;
	uintptr_t pte_count = NKPT * PTE_PER_PAGE;
	check(limit > first && limit <= pte_count, "pinned KPTphys capacity check was not respected");
	for (uintptr_t i = 0; i < pte_count; i++) {
		pt_entry_t entry = KPTphys[i];
		if (i < first || i >= limit) {
			if (entry != 0) {
				fprintf(stderr, "unexpected KPTphys[%" PRIuPTR "]=0x%016" PRIx64
				    " (expected index range [0x%" PRIxPTR ",0x%" PRIxPTR "))\n",
				    i, entry, first, limit);
			}
			check(entry == 0, "kernel alias contains a leaf outside the initial owned prefix");
			continue;
		}
		check((entry & (INTEL_PTE_VALID | INTEL_PTE_WRITE)) ==
		    (INTEL_PTE_VALID | INTEL_PTE_WRITE), "owned kernel alias leaf lacks valid/write flags");
		check(entry_address(entry) == i * PAGE_SIZE, "kernel alias leaf differs from the pinned fillkpt sequence");
		check(address_in_reservation(entry_address(entry), PAGE_SIZE),
		    "kernel alias leaf points outside the reservation");
	}

	pt_entry_t *pdpt = table_from_entry(IdlePML4[KERNEL_PML4_INDEX], "kernel PML4 entry is absent");
	check(pdpt == IdlePDPT, "kernel PML4 entry points at an unexpected PDPT");
	for (size_t i = 0; i < NPGPTD; i++) {
		pt_entry_t *ptd = table_from_entry(pdpt[i], "kernel PDPT entry is absent");
		check(ptd == IdlePTD + i * PTE_PER_PAGE, "kernel PDPT entry points at the wrong PTD page");
	}
	for (size_t i = NPGPTD; i < PTE_PER_PAGE; i++) {
		check(pdpt[i] == 0, "kernel PDPT contains an unexpected unused link");
	}
	for (size_t i = 0; i < NKPT; i++) {
		pt_entry_t *kpt = table_from_entry(IdlePTD[i], "kernel PTD entry is absent");
		check(kpt == KPTphys + i * PTE_PER_PAGE, "kernel PTD entry points at the wrong KPT page");
	}
	for (size_t i = NKPT; i < NPGPTD * PTE_PER_PAGE; i++) {
		check(IdlePTD[i] == 0, "kernel PTD contains an unexpected unused link");
	}
}

static void
verify_generated_physmap_bounds(void)
{
	uint64_t highest_phys = kernelBootArgs->PhysicalMemorySize + 4 * GB;
	check(highest_phys <= UINT64_MAX - (GB - 1), "physical-map size rounding overflowed");
	uint64_t expected_span = (highest_phys + GB - 1) & ~(GB - 1);
	check(physmap_max > physmap_base, "pinned physmap has an empty or reversed virtual range");
	uint64_t generated_span = physmap_max - physmap_base;
	check(generated_span == expected_span,
	    "pinned physmap_max differs from the source-derived rounded physical-memory limit");

	/* Probe the extracted, patched conversion helper at the actual generated limit. */
	ptov_probe_enabled = true;
	ptov_probe_start = generated_span - 1;
	ptov_probe_end = generated_span;
	check((uintptr_t)PHYSMAP_PTOV_check((void *)(uintptr_t)(generated_span - 1)) == physmap_max - 1,
	    "PHYSMAP_PTOV rejected the last address below the generated physmap_max");
	ptov_probe_start = generated_span;
	ptov_probe_end = generated_span + 1;
	panic_message[0] = '\0';
	panic_armed = true;
	if (setjmp(panic_target) == 0) {
		(void)PHYSMAP_PTOV_check((void *)(uintptr_t)generated_span);
		panic_armed = false;
		fail("PHYSMAP_PTOV accepted the generated physmap_max boundary");
	}
	panic_armed = false;
	check(strstr(panic_message, "PHYSMAP_PTOV bounds exceeded") != NULL,
	    "generated physmap_max boundary hit an unexpected guard");
	ptov_probe_enabled = false;
}

static void
verify_physmap(void)
{
	size_t leaves = 0;
	check(kernPhysPML4EntryCount > 0 &&
	    kernPhysPML4EntryCount <= KERNEL_PHYSMAP_PML4_COUNT_MAX,
	    "test profile generated an invalid physmap PML4 count");
	for (int i = kernPhysPML4Index; i < kernPhysPML4Index + kernPhysPML4EntryCount; i++) {
		pt_entry_t *l3 = table_from_entry(IdlePML4[i], "physmap PML4 entry is absent");
		for (size_t l3_index = 0; l3_index < NPDPTPG; l3_index++) {
			if (l3[l3_index] == 0) {
				continue;
			}
			pt_entry_t *l2 = table_from_entry(l3[l3_index], "physmap L3 entry is malformed");
			for (size_t l2_index = 0; l2_index < NPDPG; l2_index++) {
				pt_entry_t entry = l2[l2_index];
				if (entry == 0) {
					continue;
				}
				check((entry & (INTEL_PTE_VALID | INTEL_PTE_PS)) ==
				    (INTEL_PTE_VALID | INTEL_PTE_PS), "physmap leaf is not a valid 2 MiB mapping");
				check(address_in_reservation(entry_address(entry), NBPD),
				    "physmap leaf maps a 2 MiB range outside the Linux-owned reservation");
				uint64_t expected_pa = KVADDR(i, l3_index, 0, 0) - physmap_base + l2_index * NBPD;
				check(entry_address(entry) == expected_pa,
				    "physmap leaf is reordered or aliases a different physical page");
				leaves++;
			}
		}
	}
	check(leaves == ARENA_SIZE / NBPD, "physmap did not materialize exactly the owned 2 MiB leaves");
	verify_generated_physmap_bounds();
}

static void
verify_doublemap(void)
{
	const size_t hpages = TEST_HIB_SIZE / PAGE_SIZE;
	const size_t l1_count = (hpages + PTE_PER_PAGE - 1) / PTE_PER_PAGE;
	pt_entry_t pml4_link = IdlePML4[KERNEL_DBLMAP_PML4_INDEX];
	check((pml4_link & (INTEL_PTE_WRITE | INTEL_PTE_NX)) == INTEL_PTE_WRITE,
	    "double-map PML4 link prevents writes or enables NX");
	pt_entry_t *l3 = table_from_entry(pml4_link, "double-map PML4 entry is absent");
	check(l3 == dblmapL3, "double-map PML4 entry points at an unexpected L3 table");
	for (size_t i = 0; i < PTE_PER_PAGE; i++) {
		if (i != 5) {
			check(l3[i] == 0, "double-map L3 contains an unexpected child");
		}
	}
	pt_entry_t l3_link = l3[5];
	check((l3_link & (INTEL_PTE_WRITE | INTEL_PTE_NX)) == INTEL_PTE_WRITE,
	    "double-map L3 link prevents writes or enables NX");
	pt_entry_t *l2 = table_from_entry(l3_link, "double-map L3 child is absent");
	for (size_t l1_index = 0; l1_index < PTE_PER_PAGE; l1_index++) {
		if (l1_index >= l1_count) {
			check(l2[l1_index] == 0, "double-map L2 contains an unexpected child");
			continue;
		}
		pt_entry_t l2_link = l2[l1_index];
		check((l2_link & (INTEL_PTE_WRITE | INTEL_PTE_NX)) == INTEL_PTE_WRITE,
		    "double-map L2 link prevents writes or enables NX");
		pt_entry_t *l1 = table_from_entry(l2_link, "double-map L2 child is absent");
		for (size_t pte_index = 0; pte_index < PTE_PER_PAGE; pte_index++) {
			size_t page = l1_index * PTE_PER_PAGE + pte_index;
			pt_entry_t entry = l1[pte_index];
			if (page >= hpages) {
				check(entry == 0, "double-map L1 contains a leaf past the rounded __HIB span");
				continue;
			}
			uintptr_t expected = test_hib_segment.vmaddr + page * PAGE_SIZE;
			check((entry & INTEL_PTE_VALID) != 0, "__HIB page is absent from the double map");
			check(entry_address(entry) == expected, "double-map leaf does not match its __HIB page");
			check(address_in_reservation(entry_address(entry), PAGE_SIZE),
			    "double-map leaf points outside the reservation");
			bool effective_write = (pml4_link & INTEL_PTE_WRITE) &&
			    (l3_link & INTEL_PTE_WRITE) && (l2_link & INTEL_PTE_WRITE) &&
			    (entry & INTEL_PTE_WRITE);
			bool effective_nx = ((pml4_link | l3_link | l2_link | entry) & INTEL_PTE_NX) != 0;
			bool text = expected >= test_hib_text.addr &&
			    expected < test_hib_text.addr + round_page_64(test_hib_text.size);
			if (text) {
				check(!effective_write && !effective_nx,
				    "__HIB text translation is writable or non-executable at some level");
			} else {
				check(effective_write && effective_nx,
				    "non-text __HIB translation is not effectively writable and NX");
			}
		}
	}
}

static void
verify_valid_materialization(void)
{
	check(panic_message[0] == '\0', "valid table materialization panicked");
	check(zero_calls > 10, "table materialization did not allocate the expected page-table set");
	check(idt_remap_calls == 1, "IDT remap stub was not reached exactly once");
	check(cr3_load_calls == 1, "captured CR3 stub was not reached exactly once");
	check(captured_cr3 == (uintptr_t)ID_MAP_VTOP(IdlePML4), "captured CR3 differs from the generated root");
	check(address_in_reservation((uintptr_t)KPTphys, NKPT * PAGE_SIZE), "KPTphys is outside the reservation");
	check(address_in_reservation((uintptr_t)IdlePTD, NPGPTD * PAGE_SIZE), "IdlePTD is outside the reservation");
	check(address_in_reservation((uintptr_t)IdlePDPT, PAGE_SIZE), "IdlePDPT is outside the reservation");
	check(address_in_reservation((uintptr_t)IdlePML4, PAGE_SIZE), "IdlePML4 is outside the reservation");
	verify_kernel_alias();
	verify_physmap();
	verify_doublemap();

	size_t roots = 0;
	for (size_t i = 0; i < PTE_PER_PAGE; i++) {
		if (IdlePML4[i] != 0) {
			check(i == KERNEL_PML4_INDEX || i == (size_t)kernPhysPML4Index ||
			    i == KERNEL_DBLMAP_PML4_INDEX, "IdlePML4 contains an unexpected present entry");
			roots++;
		}
	}
	check(roots == 3, "IdlePML4 does not contain exactly the kernel, physmap and double-map roots");
}

static struct xnu_x86_page_table_snapshot
verify_bootstrap_tables(const struct xnu_x86_boot_layout *layout,
    const struct xnu_x86_boot_args *args)
{
	xnu_boot_u64 *tables = (xnu_boot_u64 *)(uintptr_t)args->kaddr;
	const struct xnu_x86_page_table_snapshot snapshot = {
		.entries = tables,
		.size = (2 + NPGPTD) * PAGE_SIZE,
		.pa = args->kaddr,
		.root_pa = args->kaddr,
		.physical_bits = 32,
	};
	const struct xnu_x86_expected_mapping low_args = {
		layout->boot_args_pa, layout->boot_args_pa, sizeof(*args), 0, XNU_X86_PAGE_USER,
	};

	/* Model the initial table addresses after rebasing, without running start.s. */
	tables[0] = (args->kaddr + PAGE_SIZE) | INTEL_PTE_VALID | INTEL_PTE_WRITE;
	tables[KERNEL_PML4_INDEX] = tables[0];
	for (unsigned int i = 0; i < NPGPTD; i++) {
		tables[PTE_PER_PAGE + i] = (args->kaddr + (2 + i) * PAGE_SIZE) |
		    INTEL_PTE_VALID | INTEL_PTE_WRITE;
	}
	check(xnu_x86_boot_ptd_build(tables + 2 * PTE_PER_PAGE, XNU_X86_BOOT_PTD_ENTRIES,
	    layout->carveout_pa, layout->carveout_size) == 0, "could not build the owned BootPTD");
	check(xnu_x86_page_table_audit(&snapshot, layout->carveout_pa, layout->carveout_size) == 0,
	    "bootstrap table snapshot failed the strict ownership audit");
	check(xnu_x86_page_table_check_mapping(&snapshot, layout->carveout_pa,
	    layout->carveout_size, &low_args) == 0, "initial low boot_args mapping is missing or wrong");
	return snapshot;
}

static struct xnu_x86_page_table_snapshot
verify_idle_ranges(uintptr_t first_free, uintptr_t hib_pa)
{
	const uint64_t kernel = KVADDR(KERNEL_PML4_INDEX, 0, 0, 0);
	/* Independent expectations for this fixture's PhysicalMemorySize and entropy. */
	const uint64_t physmap = KVADDR(KERNEL_KEXTS_INDEX - 1, 3, 0, 0);
	const uint64_t hib = KVADDR(KERNEL_DBLMAP_PML4_INDEX, 5, 0, 0);
	const uintptr_t alias_end = first_free + (NKPT + NPGPTD + 2) * PAGE_SIZE;
	const struct xnu_x86_page_table_snapshot snapshot = {
		.entries = (const xnu_boot_u64 *)first_free,
		.size = (uintptr_t)physfree - first_free,
		.pa = first_free,
		.root_pa = captured_cr3,
		.physical_bits = 32,
	};
	const struct xnu_x86_page_table_range ranges[] = {
		{ hib, hib_pa, TEST_HIB_TEXT_OFFSET, PAGE_SIZE, XNU_X86_PAGE_WRITE },
		{ hib + TEST_HIB_TEXT_OFFSET, hib_pa + TEST_HIB_TEXT_OFFSET,
		  TEST_HIB_TEXT_SIZE, PAGE_SIZE, XNU_X86_PAGE_EXEC },
		{ hib + TEST_HIB_TEXT_OFFSET + TEST_HIB_TEXT_SIZE,
		  hib_pa + TEST_HIB_TEXT_OFFSET + TEST_HIB_TEXT_SIZE,
		  TEST_HIB_SIZE - TEST_HIB_TEXT_OFFSET - TEST_HIB_TEXT_SIZE, PAGE_SIZE, XNU_X86_PAGE_WRITE },
		{ physmap + arena_start, arena_start, ARENA_SIZE, NBPD, XNU_X86_PAGE_WRITE },
		{ kernel + arena_start, arena_start, alias_end - arena_start,
		  PAGE_SIZE, XNU_X86_PAGE_WRITE | XNU_X86_PAGE_EXEC },
	};
	const size_t count = sizeof(ranges) / sizeof(ranges[0]);

	check(xnu_x86_page_table_audit_ranges(&snapshot, arena_start, ARENA_SIZE, ranges, count) == 0,
	    "generated IdlePML4 does not match the declared kernel, physmap and __HIB ranges");
	IdlePML4[0] = IdlePML4[KERNEL_PML4_INDEX];
	check(xnu_x86_page_table_audit_ranges(&snapshot, arena_start, ARENA_SIZE, ranges, count) == -ENOEXEC,
	    "the idle range audit accepted an undeclared low alias");
	IdlePML4[0] = 0;
	return snapshot;
}

static void
verify_startup_mappings(const struct xnu_x86_page_table_snapshot *root,
    const struct xnu_x86_expected_mapping *mappings, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		int err = xnu_x86_page_table_check_mapping(root, arena_start, ARENA_SIZE, &mappings[i]);
		if (err) {
			fprintf(stderr, "startup mapping VA %#" PRIx64 " in root %#" PRIx64 " failed: %d\n",
			    (uint64_t)mappings[i].va, (uint64_t)root->root_pa, err);
			fail("high startup mapping is missing or changed");
		}
	}
}

static void
verify_continuation_refusals(const struct xnu_x86_page_table_snapshot *idle,
    const struct xnu_x86_expected_mapping *text, const struct xnu_x86_expected_mapping *stack)
{
	/* Change only the last 4 KiB leaf of the startup stack in the idle root. */
	pt_entry_t *const stack_pte = &KPTphys[(stack->pa + stack->size - PAGE_SIZE) >> PAGE_SHIFT];
	const pt_entry_t saved_stack = *stack_pte;
	*stack_pte = 0;
	check(xnu_x86_page_table_check_mapping(idle, arena_start, ARENA_SIZE, stack) == -ENOENT,
	    "continuation check accepted a partially unmapped startup stack");
	*stack_pte = (saved_stack & ~PG_FRAME) | stack->pa;
	check(xnu_x86_page_table_check_mapping(idle, arena_start, ARENA_SIZE, stack) == -ERANGE,
	    "continuation check accepted different owned backing for a startup stack page");
	*stack_pte = saved_stack & ~INTEL_PTE_WRITE;
	check(xnu_x86_page_table_check_mapping(idle, arena_start, ARENA_SIZE, stack) == -EPERM,
	    "continuation check accepted a non-writable startup stack page");
	*stack_pte = saved_stack;

	pt_entry_t *const text_pte = &KPTphys[(text->pa + text->size - PAGE_SIZE) >> PAGE_SHIFT];
	const pt_entry_t saved_text = *text_pte;
	*text_pte |= INTEL_PTE_NX;
	check(xnu_x86_page_table_check_mapping(idle, arena_start, ARENA_SIZE, text) == -EPERM,
	    "continuation check accepted non-executable text in the idle root");
	*text_pte = saved_text;
}

static void
verify_rev1_refusal(uintptr_t args_pa)
{
	kernelBootArgs->Revision = kBootArgsRevision1;
	kernelBootArgs->KC_hdrs_vaddr = kernelBootArgs->kaddr;
	panic_armed = true;
	if (setjmp(panic_target) == 0) {
		linux_hosted_validate_boot_memory(kernelBootArgs, args_pa);
		panic_armed = false;
		fail("hosted boot guard accepted revision 1 with a KC header");
	}
	panic_armed = false;
	check(strcmp(panic_message, "invalid hosted XNU boot memory") == 0, "unexpected revision refusal");
	check(zero_calls == 0 && idt_remap_calls == 0 && cr3_load_calls == 0,
	    "revision refusal reached a table allocation or the transition stubs");
	kernelBootArgs->Revision = kBootArgsRevision0;
	kernelBootArgs->KC_hdrs_vaddr = 0;
	panic_message[0] = '\0';
}

static void
run_valid_case(void)
{
	const uint64_t high = KVADDR(KERNEL_PML4_INDEX, 0, 0, 0);
	const uintptr_t image_pa = arena_start + NBPD;
	const uintptr_t hib_pa = image_pa + NBPD;
	const uintptr_t text_pa = image_pa + NBPD / 2;
	unsigned char *const hib_image = (unsigned char *)hib_pa;
	unsigned char adt[XNU_X86_HOSTED_SEED_ADT_BYTES];
	unsigned char seed[XNU_X86_HOSTED_SEED_BYTES];
	const struct xnu_x86_boot_layout layout = {
		.carveout_pa = arena_start,
		.carveout_size = ARENA_SIZE,
		.boot_args_pa = arena_start + PAGE_SIZE,
		.bootstrap_bytes = REV0_BOOTSTRAP_BYTES,
		.hib_bytes = TEST_HIB_SIZE,
		.idle_kernel_pt_pages = NKPT,
	};
	struct xnu_x86_efi_memory_range map[XNU_X86_OWNED_EFI_MAP_ENTRIES];
	const struct xnu_x86_boot_args_core input = {
		.command_line = "",
		.memory_map_pa = arena_start + 2 * PAGE_SIZE,
		.memory_map_size = sizeof(map),
		.memory_map_descriptor_size = sizeof(map[0]),
		.memory_map_descriptor_version = XNU_X86_EFI_DESCRIPTOR_VERSION,
		.device_tree_pa = arena_start + 3 * PAGE_SIZE,
		.device_tree_size = sizeof(adt),
		.kernel_pa = image_pa,
		.kernel_size = NBPD + TEST_HIB_SIZE + 1,
		.boot_mem_start = layout.carveout_pa,
		.boot_mem_size = layout.carveout_size,
		.physical_memory_size = layout.carveout_size,
	};
	struct xnu_x86_boot_args args;
	boot_args pinned_args;
	/* Model the vstart continuation in __TEXT and low_intstack in __HIB,__data. */
	enum { CONTINUATION_TEXT, STARTUP_STACK };
	const struct xnu_x86_expected_mapping startup[] = {
		[CONTINUATION_TEXT] = { high + text_pa, text_pa, 2 * PAGE_SIZE,
		    XNU_X86_PAGE_EXEC, XNU_X86_PAGE_EXEC | XNU_X86_PAGE_USER },
		[STARTUP_STACK] = { high + hib_pa, hib_pa, TEST_BOOT_STACK_SIZE,
		    XNU_X86_PAGE_WRITE, XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER },
		{ high + layout.boot_args_pa, layout.boot_args_pa, sizeof(args), 0, XNU_X86_PAGE_USER },
		{ high + input.memory_map_pa, input.memory_map_pa, input.memory_map_size, 0, XNU_X86_PAGE_USER },
		{ high + input.device_tree_pa, input.device_tree_pa, input.device_tree_size,
		    XNU_X86_PAGE_WRITE, XNU_X86_PAGE_WRITE | XNU_X86_PAGE_USER },
	};
	const size_t startup_count = sizeof(startup) / sizeof(startup[0]);

	reset_case(ARENA_SIZE, hib_pa, TEST_HIB_SIZE);
	check(xnu_x86_boot_args_build_core(&args, &input) == 0, "could not build rev0 boot args");
	check(args.MemoryMap == input.memory_map_pa && args.MemoryMapSize == input.memory_map_size,
	    "rev0 boot args do not describe the planned EFI map span");
	check(args.deviceTreeP == input.device_tree_pa && args.deviceTreeLength == input.device_tree_size,
	    "rev0 boot args do not describe the planned ADT span");
	check(xnu_x86_boot_memory_map_build_owned(&args, &layout, map, sizeof(map)) == 0,
	    "could not build the EFI map for the same reservation");
	memset(seed, 0xa5, sizeof(seed));
	check(xnu_x86_boot_device_tree_build_seed(adt, sizeof(adt), seed, sizeof(seed)) == 0,
	    "could not build the fixture ADT");
	check(xnu_x86_boot_device_tree_validate(&args, adt, sizeof(adt)) == 0, "invalid fixture ADT");
	memcpy(&pinned_args, &args, sizeof(pinned_args));
	memcpy(kernelBootArgs, &pinned_args, sizeof(pinned_args));
	memcpy((void *)(uintptr_t)args.MemoryMap, map, sizeof(map));
	memcpy((void *)(uintptr_t)args.deviceTreeP, adt, sizeof(adt));
	memset(hib_image, 0xa5, TEST_HIB_SIZE);
	const struct xnu_x86_page_table_snapshot boot = verify_bootstrap_tables(&layout, &args);
	verify_startup_mappings(&boot, startup, startup_count);

	const uintptr_t first_free = round_page_64(kernelBootArgs->kaddr + kernelBootArgs->ksize);
	physfree = (char *)first_free;
	memset(&linux_hosted_memory, 0, sizeof(linux_hosted_memory));
	verify_rev1_refusal(layout.boot_args_pa);
	panic_armed = true;
	if (setjmp(panic_target) != 0) {
		panic_armed = false;
		fprintf(stderr, "valid rev0 composition panicked: %s\n", panic_message);
		exit(1);
	}
	linux_hosted_validate_boot_memory(kernelBootArgs, layout.boot_args_pa);
	check(linux_hosted_memory.start == layout.carveout_pa &&
	    linux_hosted_memory.end == layout.carveout_pa + layout.carveout_size,
	    "XNU did not bind the layout's reservation");
	Idle_PTs_init();
	panic_armed = false;

	check((uintptr_t)physfree == first_free + layout.bootstrap_bytes &&
	    map[1].PhysicalStart == (uintptr_t)physfree &&
	    map[1].Type == kEfiConventionalMemory,
	    "generated table allocations do not end at the first conventional EFI page");
	check(memcmp(kernelBootArgs, &pinned_args, sizeof(pinned_args)) == 0, "boot args were overwritten");
	check(memcmp((void *)(uintptr_t)args.MemoryMap, map, sizeof(map)) == 0, "EFI map was overwritten");
	check(memcmp((void *)(uintptr_t)args.deviceTreeP, adt, sizeof(adt)) == 0, "ADT was overwritten");
	for (size_t i = 0; i < TEST_HIB_SIZE; i++) {
		check(hib_image[i] == 0xa5, "__HIB bytes were overwritten");
	}
	verify_valid_materialization();
	const struct xnu_x86_page_table_snapshot idle = verify_idle_ranges(first_free, hib_pa);
	verify_startup_mappings(&idle, startup, startup_count);
	verify_continuation_refusals(&idle, &startup[CONTINUATION_TEXT], &startup[STARTUP_STACK]);
	puts("pinned fixture preserves high continuation, stack and metadata across both roots");
	puts("pinned rev0 boot args, EFI budget, BootPTD and generated IdlePML4 compose in userspace");
}

static void
run_refusal_case(uint64_t reservation_size, uint64_t hib_address, uint64_t hib_size,
    const char *expected_panic)
{
	reset_case(reservation_size, hib_address, hib_size);
	check(run_idle_expect_panic(), "invalid table materialization was not refused");
	check(strcmp(panic_message, expected_panic) == 0, "invalid table materialization hit the wrong guard");
	check(cr3_load_calls == 0, "invalid table materialization reached CR3 handoff");
	check(idt_remap_calls == 0, "invalid table materialization reached IDT remap");
}

static void
run_capacity_refusal(void)
{
	uint64_t too_large_hib = PTE_PER_PAGE * NBPD + PAGE_SIZE;
	uint64_t hib_address = arena_start + 8ULL * 1024 * 1024;
	reset_case(MAX_ARENA_SIZE, hib_address, too_large_hib);
	check(address_in_reservation(hib_address, round_page_64(too_large_hib)),
	    "capacity fixture does not fit inside its synthetic reservation");
	check(run_idle_expect_panic(), "oversized __HIB was not refused by the table-capacity guard");
	check(strcmp(panic_message, "hosted XNU __HIB double map outside the reservation") == 0,
	    "oversized __HIB hit the wrong fail-closed guard");
	check(cr3_load_calls == 0, "oversized __HIB reached CR3 handoff");
	check(idt_remap_calls == 0, "oversized __HIB reached IDT remap");
}

static void
run_physical_memory_limit_refusal(void)
{
	reset_case(ARENA_SIZE, arena_start + 8ULL * 1024 * 1024, TEST_HIB_SIZE);
	/* Keep this input independent of K64_MAXMEM so the pinned ceiling is tested. */
	kernelBootArgs->PhysicalMemorySize = (2ULL << 40) + PAGE_SIZE;
	check(run_idle_expect_panic(), "oversized physical memory was not refused by the development guard");
	check(strcmp(panic_message, "Installed physical memory exceeds configured maximum.") == 0,
	    "oversized physical memory hit the wrong fail-closed guard");
	check(cr3_load_calls == 0, "oversized physical memory reached CR3 handoff");
	check(idt_remap_calls == 0, "oversized physical memory reached IDT remap");
}

static void
run_physical_memory_limit_acceptance(void)
{
	reset_case(ARENA_SIZE, arena_start + 8ULL * 1024 * 1024, TEST_HIB_SIZE);
	uintptr_t hib_start = (uintptr_t)test_hib_segment.vmaddr;
	uintptr_t hib_end = hib_start + test_hib_segment.vmsize;
	unsigned char *hib_image = (unsigned char *)hib_start;
	/* The allocator's first free page follows the complete synthetic kernel image. */
	physfree = (char *)hib_end;
	memset(hib_image, 0xa5, TEST_HIB_SIZE);
	kernelBootArgs->PhysicalMemorySize = (2ULL << 40);
	panic_armed = true;
	if (setjmp(panic_target) != 0) {
		panic_armed = false;
		fail("physical memory at the pinned maximum was rejected");
	}
	Idle_PTs_init();
	panic_armed = false;
	check(panic_message[0] == '\0', "physical memory at the pinned maximum panicked");
	check((uintptr_t)physfree > hib_end,
	    "maximum-memory page-table allocations did not start after the synthetic kernel image");
	for (size_t i = 0; i < TEST_HIB_SIZE; i++) {
		check(hib_image[i] == 0xa5, "maximum-memory page-table allocation overwrote the __HIB image");
	}
	int expected_first = KERNEL_KEXTS_INDEX - TEST_MAX_PHYS_PML4_ENTRIES;
	check(kernPhysPML4EntryCount == TEST_MAX_PHYS_PML4_ENTRIES,
	    "maximum physical memory built the wrong number of physmap roots");
	check(kernPhysPML4Index == expected_first,
	    "maximum physical memory placed the physmap at the wrong PML4 index");
	check(kernPhysPML4EntryCount <= KERNEL_PHYSMAP_PML4_COUNT_MAX,
	    "maximum physical memory exceeded the pinned physmap PML4 capacity");
	for (int i = expected_first; i < expected_first + TEST_MAX_PHYS_PML4_ENTRIES; i++) {
		pt_entry_t *l3 = table_from_entry(IdlePML4[i], "maximum physical memory physmap root is absent");
		for (int previous = expected_first; previous < i; previous++) {
			check(l3 != table_from_entry(IdlePML4[previous],
			    "earlier maximum physical memory physmap root is absent"),
			    "maximum physical memory physmap roots alias the same L3 table");
		}
	}
	check(table_from_entry(IdlePML4[KERNEL_PML4_INDEX],
	    "maximum physical memory kernel root is absent") == IdlePDPT,
	    "maximum physical memory kernel root points at an unexpected PDPT");
	check(table_from_entry(IdlePML4[KERNEL_DBLMAP_PML4_INDEX],
	    "maximum physical memory double-map root is absent") == dblmapL3,
	    "maximum physical memory double-map root points at an unexpected L3 table");
	verify_kernel_alias();
	verify_physmap();
	size_t roots = 0;
	for (size_t i = 0; i < PTE_PER_PAGE; i++) {
		if (IdlePML4[i] == 0) {
			continue;
		}
		check((i >= (size_t)expected_first &&
		    i < (size_t)(expected_first + TEST_MAX_PHYS_PML4_ENTRIES)) ||
		    i == KERNEL_PML4_INDEX || i == KERNEL_DBLMAP_PML4_INDEX,
		    "maximum physical memory wrote an unexpected IdlePML4 root");
		roots++;
	}
	check(roots == TEST_MAX_PHYS_PML4_ENTRIES + 2,
	    "maximum physical memory did not populate all expected IdlePML4 roots");
	check(idt_remap_calls == 1, "maximum physical memory did not reach IDT remap exactly once");
	check(cr3_load_calls == 1, "maximum physical memory did not reach CR3 exactly once");
	check(captured_cr3 == (uintptr_t)ID_MAP_VTOP(IdlePML4),
	    "maximum physical memory loaded an unexpected page-table root");
}

int
main(void)
{
	reserve_test_arena();
	check(arena_start + ARENA_SIZE < (1ULL << 32), "test arena exceeded the pinned 4 GiB physical ceiling");
	check((arena_start >> PAGE_SHIFT) + ARENA_SIZE / PAGE_SIZE <= NKPT * PTE_PER_PAGE,
	    "test arena exceeds the pinned KPTphys index capacity");

	run_valid_case();
	run_refusal_case(2ULL * 1024 * 1024, arena_start + 8ULL * 1024 * 1024,
	    TEST_HIB_SIZE, "hosted XNU bootstrap allocation outside the reservation");
	run_refusal_case(ARENA_SIZE, arena_start + ARENA_SIZE + 2ULL * 1024 * 1024,
	    TEST_HIB_SIZE, "hosted XNU __HIB double map outside the reservation");
	run_capacity_refusal();
	run_physical_memory_limit_refusal();
	run_physical_memory_limit_acceptance();

	check(munmap(arena, MAX_ARENA_SIZE) == 0, "failed to unmap synthetic reservation");
	puts("pinned Idle_PTs_init table walk passed: owned leaves, __HIB permissions, fail-closed cases, and the 2 TiB boundary");
	return 0;
}

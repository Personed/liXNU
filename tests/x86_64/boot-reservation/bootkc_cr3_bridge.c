// SPDX-License-Identifier: GPL-2.0-only
/* Temporary Linux mappings in the verified, lease-owned XNU root. */
#include <linux/bitmap.h>
#include <linux/cc_platform.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <asm/cpu_entry_area.h>
#include <asm/desc.h>
#include <asm/irqflags.h>
#include <asm/msr.h>
#include <asm/pgtable.h>
#include <asm/special_insns.h>
#include "lixnu_bootkc_stage.h"

struct bootkc_cr3_sample {
	u64 root;
	u64 physmap_word;
	u64 hib_word;
	u64 fault_root;
	u64 fault_addr;
};

struct bootkc_msr_switch {
	u32 index;
	u64 linux_value;
	u64 xnu_value;
};

/* Fixed layout shared with lixnu_bootkc_activate_cpu in bootkc_cr3_sample.S. */
struct bootkc_cpu_switch {
	struct desc_ptr linux_idt;
	struct desc_ptr linux_gdt;
	struct desc_ptr restore_gdt;
	u16 linux_tr;
	u16 linux_ldt;
	u64 linux_gs;
	u64 linux_kernel_gs;
	u64 xnu_gs;
	u64 xnu_kernel_gs;
	struct desc_ptr xnu_idt;
	struct desc_ptr xnu_gdt;
	u16 xnu_tr;
	u16 xnu_ldt;
	struct bootkc_msr_switch syscall_msrs[7];
	unsigned long boot_exit;
	unsigned long xnu_stack;
	unsigned long xnu_frame;
};

void lixnu_bootkc_cr3_sample(unsigned long root, unsigned long physmap,
			     unsigned long hib, unsigned long fault,
			     struct bootkc_cr3_sample *sample);
unsigned long lixnu_bootkc_resume_vstart(unsigned long entry);
unsigned long lixnu_bootkc_activate_cpu(unsigned long root, unsigned long cpu,
				      unsigned long desc_load, struct bootkc_cpu_switch *state,
				      unsigned long syscall_init);

int __init lixnu_bootkc_activate_bsp(unsigned long root, const struct lixnu_bootkc_bsp *bsp)
{
	struct desc_struct shadow[GDT_ENTRIES];
	struct bootkc_cpu_switch state = {
		.boot_exit = bsp->boot_exit,
		.syscall_msrs = {
			{ .index = MSR_IA32_SYSENTER_CS },
			{ .index = MSR_IA32_SYSENTER_ESP },
			{ .index = MSR_IA32_SYSENTER_EIP },
			{ .index = MSR_STAR },
			{ .index = MSR_LSTAR },
			{ .index = MSR_SYSCALL_MASK },
			{ .index = MSR_EFER },
		},
	};
	u64 expected[] = {
		0xb, bsp->sysenter_sp, bsp->sysenter_ip, 0x001b000800000000ULL,
		bsp->syscall_ip, 0x4700, 0,
	};
	tss_desc *tss = (void *)&shadow[GDT_ENTRY_TSS];
	u64 gs, kernel_gs, value;
	unsigned int i;
	u16 ldt;

	static_assert(offsetof(struct bootkc_cpu_switch, linux_idt) == 0);
	static_assert(offsetof(struct bootkc_cpu_switch, linux_gdt) == 10);
	static_assert(offsetof(struct bootkc_cpu_switch, restore_gdt) == 20);
	static_assert(offsetof(struct bootkc_cpu_switch, linux_tr) == 30);
	static_assert(offsetof(struct bootkc_cpu_switch, linux_ldt) == 32);
	static_assert(offsetof(struct bootkc_cpu_switch, linux_gs) == 40);
	static_assert(offsetof(struct bootkc_cpu_switch, linux_kernel_gs) == 48);
	static_assert(offsetof(struct bootkc_cpu_switch, xnu_gs) == 56);
	static_assert(offsetof(struct bootkc_cpu_switch, xnu_kernel_gs) == 64);
	static_assert(offsetof(struct bootkc_cpu_switch, xnu_idt) == 72);
	static_assert(offsetof(struct bootkc_cpu_switch, xnu_gdt) == 82);
	static_assert(offsetof(struct bootkc_cpu_switch, xnu_tr) == 92);
	static_assert(offsetof(struct bootkc_cpu_switch, xnu_ldt) == 94);
	static_assert(offsetof(struct bootkc_cpu_switch, syscall_msrs) == 96);
	static_assert(offsetof(struct bootkc_cpu_switch, boot_exit) == 264);
	static_assert(offsetof(struct bootkc_cpu_switch, xnu_stack) == 272);
	static_assert(offsetof(struct bootkc_cpu_switch, xnu_frame) == 280);
	static_assert(sizeof(struct bootkc_msr_switch) == 24);
	static_assert(offsetof(struct bootkc_msr_switch, index) == 0);
	static_assert(offsetof(struct bootkc_msr_switch, linux_value) == 8);
	static_assert(offsetof(struct bootkc_msr_switch, xnu_value) == 16);
	BUILD_BUG_ON(ARRAY_SIZE(state.syscall_msrs) != ARRAY_SIZE(expected));

	if (!irqs_disabled() || !boot_cpu_has(X86_FEATURE_SEP) ||
	    (boot_cpu_data.x86_vendor != X86_VENDOR_INTEL && boot_cpu_data.x86_vendor != X86_VENDOR_AMD))
		return -EOPNOTSUPP;
	for (i = 0; i < ARRAY_SIZE(expected); i++) {
		struct bootkc_msr_switch *msr = &state.syscall_msrs[i];

		if (rdmsrl_safe(msr->index, &msr->linux_value))
			return -EOPNOTSUPP;
		if (boot_cpu_data.x86_vendor == X86_VENDOR_AMD &&
		    msr->index >= MSR_IA32_SYSENTER_CS && msr->index <= MSR_IA32_SYSENTER_EIP)
			expected[i] = msr->linux_value;
		if (msr->index == MSR_EFER)
			expected[i] = msr->linux_value | EFER_SCE;
	}
	store_idt(&state.linux_idt);
	native_store_gdt(&state.linux_gdt);
	state.linux_tr = native_store_tr();
	asm volatile("sldt %0" : "=m" (state.linux_ldt));
	if (state.linux_gdt.size != sizeof(shadow) - 1 ||
	    state.linux_tr != GDT_ENTRY_TSS * sizeof(shadow[0]) || state.linux_ldt)
		return -EOPNOTSUPP;
	memcpy(shadow, (const void *)state.linux_gdt.address, sizeof(shadow));
	if (!tss->p || tss->type != 0xb)
		return -EBADMSG;
	tss->type = 9;
	state.restore_gdt.size = state.linux_gdt.size;
	state.restore_gdt.address = (unsigned long)shadow;
	rdmsrl(MSR_GS_BASE, state.linux_gs);
	rdmsrl(MSR_KERNEL_GS_BASE, state.linux_kernel_gs);

	if (lixnu_bootkc_activate_cpu(root, bsp->cpu, bsp->desc_load, &state, bsp->syscall_init) != root)
		return -EIO;
	rdmsrl(MSR_GS_BASE, gs);
	rdmsrl(MSR_KERNEL_GS_BASE, kernel_gs);
	asm volatile("sldt %0" : "=m" (ldt));
	if (gs != state.linux_gs || kernel_gs != state.linux_kernel_gs ||
	    ldt != state.linux_ldt ||
	    memcmp(shadow, (const void *)state.linux_gdt.address, sizeof(shadow)))
		return -EIO;
	if (state.xnu_stack != bsp->boot_stack || state.xnu_frame != bsp->boot_stack - 16) {
		pr_info("LIXNU_BOOTKC_I386_INIT_REFUSED stack=%#lx frame=%#lx\n",
			state.xnu_stack, state.xnu_frame);
		return -EBADMSG;
	}
	if (state.xnu_idt.address != bsp->idt || state.xnu_idt.size != 0x1000 ||
	    state.xnu_gdt.address != bsp->gdt || state.xnu_gdt.size != 0x97 ||
	    state.xnu_ldt != 0x30 || state.xnu_tr != 0x40 ||
	    state.xnu_gs != bsp->cpu || state.xnu_kernel_gs != bsp->cpu) {
		pr_info("LIXNU_BOOTKC_DESC_LOAD_REFUSED idt=%#lx:%#x gdt=%#lx:%#x ldt=%#x tr=%#x gs=%#llx kernel_gs=%#llx\n",
			state.xnu_idt.address, state.xnu_idt.size, state.xnu_gdt.address,
			state.xnu_gdt.size, state.xnu_ldt, state.xnu_tr, state.xnu_gs,
			state.xnu_kernel_gs);
		return -EBADMSG;
	}
	for (i = 0; i < ARRAY_SIZE(expected); i++) {
		const struct bootkc_msr_switch *msr = &state.syscall_msrs[i];

		if (rdmsrl_safe(msr->index, &value) || value != msr->linux_value)
			return -EIO;
		if (msr->xnu_value != expected[i]) {
			pr_info("LIXNU_BOOTKC_SYSCALL_MSR_REFUSED msr=%#x actual=%#llx expected=%#llx\n",
				msr->index, msr->xnu_value, expected[i]);
			return -EBADMSG;
		}
	}
	return 0;
}

static bool __init inherited_address(unsigned long va, const unsigned long *top,
				     const unsigned long *kernel)
{
	if (pgd_index(va) == PTRS_PER_PGD - 1)
		return test_bit(pud_index(va), kernel);
	return test_bit(pgd_index(va), top);
}

static int __init check_bridge(const u64 *native, const u64 *host, unsigned int skip,
			      unsigned long *copy)
{
	unsigned int i;

	for (i = 0; i < PTRS_PER_PGD; i++) {
		if (i == skip || !READ_ONCE(host[i]))
			continue;
		if (native[i])
			return -EBUSY;
		set_bit(i, copy);
	}
	return 0;
}

static bool __init linux_bridge_ready(const unsigned long *top, const unsigned long *kernel)
{
	const struct cpu_entry_area *cea = get_cpu_entry_area(raw_smp_processor_id());
	struct desc_ptr idt, gdt;
	u64 gs;

	store_idt(&idt);
	native_store_gdt(&gdt);
	rdmsrl(MSR_GS_BASE, gs);
	return inherited_address(idt.address, top, kernel) &&
	       inherited_address(idt.address + idt.size, top, kernel) &&
	       inherited_address(gdt.address, top, kernel) &&
	       inherited_address(gdt.address + gdt.size, top, kernel) &&
	       inherited_address((unsigned long)cea, top, kernel) &&
	       inherited_address((unsigned long)cea + sizeof(*cea) - 1, top, kernel) &&
	       inherited_address((unsigned long)&idt, top, kernel) &&
	       inherited_address(gs, top, kernel) &&
	       inherited_address((unsigned long)lixnu_bootkc_resume_vstart, top, kernel) &&
	       inherited_address((unsigned long)lixnu_bootkc_resume_vstart + 63, top, kernel) &&
	       inherited_address((unsigned long)lixnu_bootkc_cr3_sample, top, kernel) &&
	       inherited_address((unsigned long)lixnu_bootkc_cr3_sample + 127, top, kernel) &&
	       inherited_address((unsigned long)lixnu_bootkc_activate_cpu, top, kernel) &&
	       inherited_address((unsigned long)lixnu_bootkc_activate_cpu + 383, top, kernel);
}

static bool __init linux_alias_present(unsigned long addr)
{
	unsigned int level;
	pte_t *ptr = lookup_address(addr, &level);

	return ptr && (pte_val(*ptr) & _PAGE_PRESENT);
}

int __init lixnu_bootkc_load_cr3(unsigned long xnu_root_pa, unsigned long physmap_va,
				unsigned long hib_va, unsigned long fault_va,
				u64 args_word, u64 hib_word, unsigned long tail,
				int (*activate_bsp)(unsigned long root, unsigned long hib))
{
	const unsigned int last = PTRS_PER_PGD - 1;
	const unsigned long unsupported = X86_CR4_PCIDE | X86_CR4_LA57;
	struct bootkc_cr3_sample sample = {};
	DECLARE_BITMAP(top, PTRS_PER_PGD) = {};
	DECLARE_BITMAP(kernel, PTRS_PER_PUD) = {};
	struct desc_ptr linux_idt, linux_gdt, idt_after, gdt_after;
	unsigned long linux_root_value, restored_root_value, observed_tail_root = 0;
	unsigned long linux_cr2, linux_tr, i, irqflags;
	const u64 *linux_root, *linux_pdpt;
	u64 *xnu_root, *xnu_pdpt;
	int err;

	if (!boot_cpu_has(X86_FEATURE_HYPERVISOR) || boot_cpu_has(X86_FEATURE_PTI) ||
	    cc_platform_has(CC_ATTR_MEM_ENCRYPT) || (__read_cr4() & unsupported) || current->mm)
		return -EOPNOTSUPP;
	/* The caller verified all owned XNU tables before this transition. */
	xnu_root = __va(xnu_root_pa);
	xnu_pdpt = __va(xnu_root[last] & PTE_PFN_MASK);
	local_irq_save(irqflags);
	linux_root_value = __read_cr3();
	linux_cr2 = read_cr2();
	store_idt(&linux_idt);
	native_store_gdt(&linux_gdt);
	linux_tr = native_store_tr();
	linux_root = __va(read_cr3_pa());
	if (!(READ_ONCE(linux_root[last]) & _PAGE_PRESENT) ||
	    linux_alias_present(physmap_va) || linux_alias_present(hib_va) ||
	    linux_alias_present(fault_va)) {
		err = -EBUSY;
		goto out_irq;
	}
	linux_pdpt = __va(READ_ONCE(linux_root[last]) & PTE_PFN_MASK);
	err = check_bridge(xnu_root, linux_root, last, top);
	if (err)
		goto out_irq;
	/* PDPT slot zero belongs to the XNU bootstrap window in both roots. */
	err = check_bridge(xnu_pdpt, linux_pdpt, 0, kernel);
	if (err)
		goto out_irq;
	if (!linux_bridge_ready(top, kernel)) {
		err = -EACCES;
		goto out_irq;
	}

	for_each_set_bit(i, top, PTRS_PER_PGD)
		WRITE_ONCE(xnu_root[i], READ_ONCE(linux_root[i]));
	for_each_set_bit(i, kernel, PTRS_PER_PUD)
		WRITE_ONCE(xnu_pdpt[i], READ_ONCE(linux_pdpt[i]));

	lixnu_bootkc_cr3_sample(xnu_root_pa, physmap_va, hib_va, fault_va, &sample);
	restored_root_value = __read_cr3();
	if (restored_root_value == linux_root_value && sample.root == xnu_root_pa &&
	    sample.physmap_word == args_word && sample.hib_word == hib_word &&
	    sample.fault_root == xnu_root_pa && sample.fault_addr == fault_va)
		observed_tail_root = lixnu_bootkc_resume_vstart(tail);
	if (observed_tail_root == xnu_root_pa && __read_cr3() == linux_root_value)
		err = activate_bsp(xnu_root_pa, hib_va);
	write_cr2(linux_cr2);
	store_idt(&idt_after);
	native_store_gdt(&gdt_after);

	for_each_set_bit(i, kernel, PTRS_PER_PUD)
		WRITE_ONCE(xnu_pdpt[i], 0);
	for_each_set_bit(i, top, PTRS_PER_PGD)
		WRITE_ONCE(xnu_root[i], 0);
	if (sample.root != xnu_root_pa || sample.fault_root != xnu_root_pa ||
	    memcmp(&linux_idt, &idt_after, sizeof(linux_idt)) ||
	    memcmp(&linux_gdt, &gdt_after, sizeof(linux_gdt)) || linux_tr != native_store_tr() ||
	    linux_root_value != restored_root_value || read_cr2() != linux_cr2 ||
	    observed_tail_root != xnu_root_pa || __read_cr3() != linux_root_value ||
	    sample.physmap_word != args_word || sample.hib_word != hib_word ||
	    sample.fault_addr != fault_va)
		err = -EIO;
out_irq:
	local_irq_restore(irqflags);
	if (!err)
		pr_info("LIXNU_BOOTKC_CR3 root=%#llx physmap=verified hib=verified fault=%#llx linux=restored idt_gdt_tr=unchanged\n",
			sample.root, sample.fault_addr);
	return err;
}

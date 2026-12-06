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

void lixnu_bootkc_cr3_sample(unsigned long root, unsigned long physmap,
			     unsigned long hib, unsigned long fault,
			     struct bootkc_cr3_sample *sample);
unsigned long lixnu_bootkc_resume_vstart(unsigned long entry);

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
	       inherited_address((unsigned long)lixnu_bootkc_cr3_sample + 127, top, kernel);
}

static bool __init linux_alias_present(unsigned long addr)
{
	unsigned int level;
	pte_t *ptr = lookup_address(addr, &level);

	return ptr && (pte_val(*ptr) & _PAGE_PRESENT);
}

int __init lixnu_bootkc_load_cr3(unsigned long xnu_root_pa, unsigned long physmap_va,
				unsigned long hib_va, unsigned long fault_va,
				u64 args_word, u64 hib_word, unsigned long tail)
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

// SPDX-License-Identifier: GPL-2.0-only
#include <linux/cc_platform.h>
#include <linux/cpumask.h>
#include <linux/init.h>
#include <linux/irqflags.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/preempt.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <asm/cpufeature.h>
#ifdef __has_include
#if __has_include(<asm/cpuid/api.h>)
#include <asm/cpuid/api.h>
#endif
#endif
#include <asm/io.h>
#include <asm/msr.h>
#include <asm/processor.h>
#include <asm/special_insns.h>

#include "cr3_switch_layout.h"
#include "fki_x86_64_cr3.h"

#define CR3_PROBE_LOW_ALIAS (16UL << 39)
#define CR3_PROBE_KERNEL_ALIAS 0xffffff8000000000UL /* XNU VM_MIN_KERNEL_ADDRESS */
#define CR3_PROBE_FIRST_CANARY  0x4352335346495253ULL
#define CR3_PROBE_SECOND_CANARY 0x435233535345434fULL

enum cr3_probe_page {
	PROBE_ROOT,
	PROBE_PDPT,
	PROBE_PD,
	PROBE_PT,
	PROBE_MARKER,
	PROBE_NR_PAGES,
};

struct cr3_switch_observation {
	unsigned long before;
	unsigned long first_root;
	unsigned long second_root;
	unsigned long after;
	u64 first_value;
	u64 second_value;
	unsigned long fault_before;
	unsigned long fault_root;
	unsigned long fault_cr2;
	unsigned long fault_after;
	unsigned long fault_addr;
};

int x86_cr3_switch_pair(unsigned long first_cr3, unsigned long second_cr3,
			unsigned long alias, bool abort, struct cr3_switch_observation *out);
int x86_cr3_fault_private(unsigned long private_cr3, unsigned long fault_addr,
			  struct cr3_switch_observation *out);

static bool qemu_tcg(void)
{
	unsigned int vendor[3], max_leaf;

	if (!boot_cpu_has(X86_FEATURE_HYPERVISOR))
		return false;
	cpuid(0x40000000, &max_leaf, &vendor[0], &vendor[1], &vendor[2]);
	return max_leaf >= 0x40000000 &&
	       !memcmp(vendor, "TCGTCGTCGTCG", sizeof(vendor));
}

static int check_profile(void)
{
	unsigned long cr4 = __read_cr4();
	unsigned long unsupported = X86_CR4_PCIDE | X86_CR4_LA57;
	u32 efer_low, efer_high;
	u64 efer;

#ifdef X86_CR4_LAM_SUP
	unsupported |= X86_CR4_LAM_SUP;
#endif
#ifdef X86_CR4_LASS
	unsupported |= X86_CR4_LASS;
#endif
	if (!qemu_tcg()) {
		pr_err("x86-cr3-switch: requires the QEMU TCG CPUID signature\n");
		return -EOPNOTSUPP;
	}
	if (PAGE_SIZE != FKI_X86_CR3_PAGE_SIZE || boot_cpu_has(X86_FEATURE_PTI) ||
	    cc_platform_has(CC_ATTR_MEM_ENCRYPT) || (cr4 & unsupported)) {
		pr_err("x86-cr3-switch: unsupported TCG paging profile (CR4=%#lx required-clear=%#lx PTI=%d encryption=%d)\n",
		       cr4, unsupported, boot_cpu_has(X86_FEATURE_PTI),
		       cc_platform_has(CC_ATTR_MEM_ENCRYPT));
		return -EOPNOTSUPP;
	}
	if (num_possible_cpus() != 1) {
		pr_err("x86-cr3-switch: requires exactly one possible CPU\n");
		return -EOPNOTSUPP;
	}
	rdmsr(MSR_EFER, efer_low, efer_high);
	efer = (u64)efer_high << 32 | efer_low;
	if (!(efer & EFER_NX))
		return -EOPNOTSUPP;
	return 0;
}

static void populate_alias(struct page **pages, const u64 *linux_root,
			   const u64 *linux_pdpt, u64 root_entry,
			   unsigned long alias, u64 canary)
{
	u64 *root = page_address(pages[PROBE_ROOT]);
	u64 *pdpt = page_address(pages[PROBE_PDPT]);
	u64 *pd = page_address(pages[PROBE_PD]);
	u64 *pt = page_address(pages[PROBE_PT]);

	memcpy(root, linux_root, PAGE_SIZE);
	if (linux_pdpt)
		memcpy(pdpt, linux_pdpt, PAGE_SIZE);
	else
		memset(pdpt, 0, PAGE_SIZE);
	root[pgd_index(alias)] = page_to_phys(pages[PROBE_PDPT]) |
				(root_entry & ~PTE_PFN_MASK) | _PAGE_PRESENT;
	pdpt[pud_index(alias)] = page_to_phys(pages[PROBE_PD]) | _PAGE_PRESENT;
	pd[pmd_index(alias)] = page_to_phys(pages[PROBE_PT]) | _PAGE_PRESENT;
	pt[pte_index(alias)] = page_to_phys(pages[PROBE_MARKER]) |
			       _PAGE_PRESENT | _PAGE_NX;
	*(u64 *)page_address(pages[PROBE_MARKER]) = canary;
}

static bool preserves_linux_pdpt(const u64 *linux_pdpt, struct page *new_pdpt,
				 unsigned int alias_slot)
{
	const u64 *pdpt = page_address(new_pdpt);
	const u64 hardware_bits = _PAGE_ACCESSED | _PAGE_DIRTY;
	unsigned int slot;

	for (slot = 0; slot < PTRS_PER_PUD; slot++) {
		if (slot != alias_slot &&
		    ((READ_ONCE(linux_pdpt[slot]) ^ pdpt[slot]) & ~hardware_bits))
			return false;
	}
	return true;
}

static int find_vacant_linux_pdpt(u64 root_entry, unsigned long alias,
				  const u64 **linux_pdpt)
{
	unsigned long pfn = (root_entry & PTE_PFN_MASK) >> PAGE_SHIFT;
	const u64 *pdpt;

	if (!(root_entry & _PAGE_PRESENT) || (root_entry & _PAGE_PSE))
		return -EOPNOTSUPP;
	if (!pfn_valid(pfn))
		return -EFAULT;
	pdpt = page_address(pfn_to_page(pfn));
	if (!pdpt)
		return -EFAULT;
	if (READ_ONCE(pdpt[pud_index(alias)]))
		return -EBUSY;
	*linux_pdpt = pdpt;
	return 0;
}

static bool fault_page_is_absent(struct page **pages, unsigned long fault_addr)
{
	const u64 *pt = page_address(pages[PROBE_PT]);

	return READ_ONCE(pt[pte_index(fault_addr)]) == 0;
}

typedef int (*cr3_switch_call_t)(void *context, unsigned long first_cr3,
				 unsigned long second_cr3,
				 unsigned long alias, bool abort,
				 struct cr3_switch_observation *out);

static int preflight_linux_alias(const u64 *linux_root,
				 unsigned long host_text, unsigned long alias,
				 u64 *root_entry_out,
				 const u64 **linux_pdpt_out)
{
	unsigned int root_slot = pgd_index(alias);
	const u64 *linux_pdpt = NULL;
	u64 root_entry = READ_ONCE(linux_root[root_slot]);
	int ret;

	if (alias == CR3_PROBE_KERNEL_ALIAS) {
		const u64 *occupied_pdpt;

		if (pgd_index(host_text) != root_slot)
			return -EOPNOTSUPP;
		ret = find_vacant_linux_pdpt(root_entry, alias, &linux_pdpt);
		if (ret)
			return ret;
		if (!(READ_ONCE(linux_pdpt[pud_index(host_text)]) & _PAGE_PRESENT))
			return -EFAULT;
		if (find_vacant_linux_pdpt(root_entry, host_text,
					   &occupied_pdpt) != -EBUSY)
			return -EIO;
	} else if (root_entry) {
		return -EBUSY;
	}

	if (root_entry_out)
		*root_entry_out = root_entry;
	if (linux_pdpt_out)
		*linux_pdpt_out = linux_pdpt;
	return 0;
}

/* Run the same fail-closed gate used by the live path before calling CR3 code. */
static int guarded_cr3_switch(const u64 *linux_root,
			      unsigned long host_text, unsigned long alias,
			      unsigned long first_cr3, unsigned long second_cr3,
			      bool abort, struct cr3_switch_observation *out,
			      cr3_switch_call_t switch_call, void *context)
{
	int ret;

	ret = preflight_linux_alias(linux_root, host_text, alias, NULL, NULL);
	if (ret)
		return ret;
	pr_info("x86-cr3-switch: switch attempt alias=%#lx\n", alias);
	return switch_call(context, first_cr3, second_cr3, alias, abort, out);
}

static int live_cr3_switch(void *context, unsigned long first_cr3,
			   unsigned long second_cr3, unsigned long alias,
			   bool abort,
			   struct cr3_switch_observation *out)
{
	(void)context;
	return x86_cr3_switch_pair(first_cr3, second_cr3, alias, abort, out);
}

static int count_cr3_switch(void *context, unsigned long first_cr3,
			    unsigned long second_cr3, unsigned long alias,
			    bool abort,
			    struct cr3_switch_observation *out)
{
	unsigned int *calls = context;

	(void)first_cr3;
	(void)second_cr3;
	(void)alias;
	(void)abort;
	(void)out;
	(*calls)++;
	return -EIO;
}

static int verify_occupied_alias_refusal(struct page **scratch,
					 const u64 *linux_root,
					 const u64 *linux_pdpt,
					 unsigned long host_text,
					 u64 linux_root_entry)
{
	unsigned long alias = CR3_PROBE_KERNEL_ALIAS;
	struct cr3_switch_observation obs = {};
	u64 *fake_root = page_address(scratch[PROBE_ROOT]);
	u64 *fake_pdpt = page_address(scratch[PROBE_PDPT]);
	unsigned int switch_calls = 0;
	int ret;

	if (!linux_pdpt)
		return -EINVAL;
	memcpy(fake_root, linux_root, PAGE_SIZE);
	memcpy(fake_pdpt, linux_pdpt, PAGE_SIZE);
	if (READ_ONCE(fake_pdpt[pud_index(host_text)]) !=
	    READ_ONCE(linux_pdpt[pud_index(host_text)]))
		return -EIO;
	fake_pdpt[pud_index(alias)] = page_to_phys(scratch[PROBE_PD]) |
					     _PAGE_PRESENT;
	fake_root[pgd_index(alias)] = page_to_phys(scratch[PROBE_PDPT]) |
					     (linux_root_entry & ~PTE_PFN_MASK) |
					     _PAGE_PRESENT;
	ret = guarded_cr3_switch(fake_root, host_text, alias, 0, 0, false,
				 &obs, count_cr3_switch, &switch_calls);
	if (ret != -EBUSY || switch_calls)
		return -EIO;
	pr_info("x86-cr3-switch: occupied XNU alias refused with schedule() preserved "
		"before CR3 dispatch (calls=%u)\n",
		switch_calls);
	return 0;
}

static int actual_cr3_switch(const u64 *linux_root,
			    unsigned long host_text, unsigned long alias,
			    unsigned long first_cr3, unsigned long second_cr3,
			    bool abort, struct cr3_switch_observation *out)
{
	return guarded_cr3_switch(linux_root, host_text, alias, first_cr3,
				  second_cr3, abort, out, live_cr3_switch, NULL);
}

/*
 * The single possible CPU keeps the copied Linux root stable while the
 * caller disables IRQs and preemption. All original mappings are copied,
 * including those used by asynchronous handlers. Both roots use the same
 * supervisor-only, read-only, NX and non-global alias with different
 * backing pages. Linux keeps identical mappings for its global translations.
 */
static int run_switch(struct page **first, struct page **second,
		      unsigned long alias, bool abort)
{
	struct cr3_switch_observation obs = {};
	struct fki_x86_cr3 saved;
	unsigned long irq_flags, saved_raw, first_raw, second_raw, pfn;
	unsigned long host_text = (unsigned long)schedule;
	unsigned int root_slot = pgd_index(alias);
	unsigned int pdpt_slot = pud_index(alias);
	const u64 *linux_root, *linux_pdpt = NULL;
	u64 root_entry;
	int ret;

	preempt_disable();
	local_irq_save(irq_flags);
	saved_raw = __read_cr3();
	ret = fki_x86_decode_cr3(saved_raw, boot_cpu_data.x86_phys_bits,
				 false, false, &saved);
	if (ret)
		goto out;
	pfn = saved.root_pa >> PAGE_SHIFT;
	if (!pfn_valid(pfn)) {
		ret = -EFAULT;
		goto out;
	}
	linux_root = page_address(pfn_to_page(pfn));
	if (!linux_root) {
		ret = -EFAULT;
		goto out;
	}
	ret = preflight_linux_alias(linux_root, host_text, alias,
				    &root_entry, &linux_pdpt);
	if (ret) {
		pr_err("x86-cr3-switch: Linux page tables cannot host alias=%#lx: %d\n",
		       alias, ret);
		goto out;
	}
	if (alias == CR3_PROBE_KERNEL_ALIAS) {
		if (!abort) {
			ret = verify_occupied_alias_refusal(first, linux_root,
							    linux_pdpt, host_text,
							    root_entry);
			if (ret)
				goto out;
		}
		pr_info("x86-cr3-switch: live Linux schedule() mapping is present\n");
	}
	first_raw = page_to_phys(first[PROBE_ROOT]) | saved.cache_flags;
	second_raw = page_to_phys(second[PROBE_ROOT]) | saved.cache_flags;
	if (first_raw == saved_raw || second_raw == saved_raw || first_raw == second_raw) {
		ret = -EINVAL;
		goto out;
	}
	populate_alias(first, linux_root, linux_pdpt, root_entry, alias, CR3_PROBE_FIRST_CANARY);
	populate_alias(second, linux_root, linux_pdpt, root_entry, alias, CR3_PROBE_SECOND_CANARY);
	if (linux_pdpt &&
	    (!preserves_linux_pdpt(linux_pdpt, first[PROBE_PDPT], pdpt_slot) ||
	     !preserves_linux_pdpt(linux_pdpt, second[PROBE_PDPT], pdpt_slot))) {
		ret = -EIO;
		goto out;
	}
	if (!fault_page_is_absent(first, alias + PAGE_SIZE) ||
	    !fault_page_is_absent(second, alias + PAGE_SIZE)) {
		ret = -EIO;
		goto out;
	}
	ret = actual_cr3_switch(linux_root, host_text, alias, first_raw,
				second_raw, abort, &obs);
	/* A live private root must remain owned and must not resume scheduling. */
	if (unlikely(__read_cr3() != saved_raw))
		panic("x86-cr3-switch: failed to restore Linux CR3");
	if (ret != (abort ? -ECANCELED : 0) || obs.before != saved_raw ||
	    obs.first_root != first_raw || obs.second_root != second_raw ||
	    obs.after != saved_raw || obs.first_value != CR3_PROBE_FIRST_CANARY ||
	    obs.second_value != CR3_PROBE_SECOND_CANARY ||
	    READ_ONCE(linux_root[root_slot]) != root_entry ||
	    (linux_pdpt && READ_ONCE(linux_pdpt[pdpt_slot]))) {
		ret = -EIO;
		goto out;
	}
	if (!abort && alias == CR3_PROBE_KERNEL_ALIAS) {
		struct cr3_switch_observation fault = {};
		unsigned long fault_addr = alias + PAGE_SIZE;

		ret = x86_cr3_fault_private(first_raw, fault_addr, &fault);
		/* Do not re-enable Linux execution if the assembly failed to restore CR3. */
		if (unlikely(__read_cr3() != saved_raw))
			panic("x86-cr3-switch: failed to restore Linux CR3 after #PF");
		if (ret != -EFAULT || fault.fault_before != saved_raw ||
		    fault.fault_root != first_raw || fault.fault_cr2 != fault_addr ||
		    fault.fault_after != saved_raw || fault.fault_addr != fault_addr) {
			pr_err("x86-cr3-switch: private-root #PF recovery mismatch alias=%#lx status=%d before=%#lx root=%#lx cr2=%#lx after=%#lx expected=%#lx\n",
			       alias, ret, fault.fault_before, fault.fault_root,
			       fault.fault_cr2, fault.fault_after, fault_addr);
			ret = -EIO;
			goto out;
		}
		pr_info("x86-cr3-switch: private-root #PF return verified alias=%#lx cr2=%#lx cr3=%#lx->%#lx\n",
			alias, fault.fault_cr2, fault.fault_root, fault.fault_after);
	}
	ret = 0;
out:
	local_irq_restore(irq_flags);
	preempt_enable();
	return ret;
}

static int __init cr3_switch_probe_init(void)
{
	const unsigned long aliases[] = {CR3_PROBE_LOW_ALIAS, CR3_PROBE_KERNEL_ALIAS};
	struct page *pages[2 * PROBE_NR_PAGES];
	struct page **first = pages;
	struct page **second = &pages[PROBE_NR_PAGES];
	unsigned int i, j;
	int ret;

	static_assert(offsetof(struct cr3_switch_observation, before) == CR3_SWITCH_BEFORE);
	static_assert(offsetof(struct cr3_switch_observation, first_root) == CR3_SWITCH_FIRST_ROOT);
	static_assert(offsetof(struct cr3_switch_observation, second_root) == CR3_SWITCH_SECOND_ROOT);
	static_assert(offsetof(struct cr3_switch_observation, after) == CR3_SWITCH_AFTER);
	static_assert(offsetof(struct cr3_switch_observation, first_value) == CR3_SWITCH_FIRST_VALUE);
	static_assert(offsetof(struct cr3_switch_observation, second_value) == CR3_SWITCH_SECOND_VALUE);
	static_assert(offsetof(struct cr3_switch_observation, fault_before) == CR3_SWITCH_FAULT_BEFORE);
	static_assert(offsetof(struct cr3_switch_observation, fault_root) == CR3_SWITCH_FAULT_ROOT);
	static_assert(offsetof(struct cr3_switch_observation, fault_cr2) == CR3_SWITCH_FAULT_CR2);
	static_assert(offsetof(struct cr3_switch_observation, fault_after) == CR3_SWITCH_FAULT_AFTER);
	static_assert(offsetof(struct cr3_switch_observation, fault_addr) == CR3_SWITCH_FAULT_ADDR);
	ret = check_profile();
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(pages); i++) {
		pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO);
		if (!pages[i]) {
			ret = -ENOMEM;
			goto free_pages;
		}
	}
	for (j = 0; j < ARRAY_SIZE(aliases); j++) {
		ret = run_switch(first, second, aliases[j], false);
		if (ret)
			break;
		pr_info("x86-cr3-switch: return verified alias=%#lx\n", aliases[j]);
		ret = run_switch(first, second, aliases[j], true);
		if (ret)
			break;
		pr_info("x86-cr3-switch: abort verified alias=%#lx\n", aliases[j]);
	}
free_pages:
	while (i)
		__free_page(pages[--i]);
	return ret;
}

static void __exit cr3_switch_probe_exit(void)
{
}

module_init(cr3_switch_probe_init);
module_exit(cr3_switch_probe_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Disposable QEMU TCG x86 CR3 switch probe");

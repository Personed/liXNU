// SPDX-License-Identifier: GPL-2.0-only
/* Ordinary Linux call to a bounded XNU-header reader in a disposable guest. */
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/vmalloc.h>
#include <asm/msr.h>
#include <asm/pgtable.h>
#include <asm/special_insns.h>
#include "boot.h"
#include "x86_64_cooperative_boot_reader.h"

static unsigned long leaf_flags(unsigned long address, unsigned int *level)
{
	pte_t *pte = lookup_address(address, level);

	return pte ? pte_val(*pte) : 0;
}

static bool reader_text_is_protected(void)
{
	unsigned long text = (unsigned long)xnu_x86_cooperative_read_boot_args;
	struct page *page = vmalloc_to_page((void *)text);
	unsigned long direct, text_flags, direct_flags;
	unsigned int text_level, direct_level;
	unsigned long mask = _PAGE_PRESENT | _PAGE_RW | _PAGE_NX;

	/* The VM runner checks the symbol size before assembling the initramfs. */
	if (!page || offset_in_page(text) > PAGE_SIZE - 128)
		return false;
	direct = (unsigned long)page_address(page);
	if (!direct || virt_to_page(direct) != page)
		return false;
	text_flags = leaf_flags(text, &text_level);
	direct_flags = leaf_flags(direct, &direct_level);
	return (text_flags & mask) == _PAGE_PRESENT &&
	       (direct_flags & mask) == (_PAGE_PRESENT | _PAGE_NX) &&
	       text_level == PG_LEVEL_4K && direct_level == PG_LEVEL_4K;
}

static int __init reader_probe_init(void)
{
	unsigned long cr0, cr3, cr4;
	unsigned int guard_level;
	u64 efer, gs_base, after_efer, after_gs_base;
	boot_args *args;
	int cpu, accepted, rejected, ret = -EINVAL;
	bool same_state;

	BUILD_BUG_ON(sizeof(*args) != PAGE_SIZE);
	if (!reader_text_is_protected())
		return -EACCES;
	args = vzalloc(PAGE_SIZE);
	if (!args)
		return -ENOMEM;
	if (leaf_flags((unsigned long)args + PAGE_SIZE, &guard_level) & _PAGE_PRESENT)
		goto out;

	args->Version = kBootArgsVersion;
	args->Revision = kBootArgsRevision1;
	/* The reader may not follow an embedded address into the guard page. */
	args->KC_hdrs_vaddr = (unsigned long)args + PAGE_SIZE;
	cpu = get_cpu();
	cr0 = read_cr0();
	cr3 = __read_cr3();
	cr4 = __read_cr4();
	rdmsrl(MSR_EFER, efer);
	rdmsrl(MSR_GS_BASE, gs_base);
	if (!(cr0 & X86_CR0_WP) || !(efer & EFER_NX) || (cr4 & X86_CR4_LA57)) {
		put_cpu();
		goto out;
	}
	accepted = xnu_x86_cooperative_read_boot_args(args, sizeof(*args));
	rejected = xnu_x86_cooperative_read_boot_args((char *)args + PAGE_SIZE,
						    sizeof(*args) - 1);
	rdmsrl(MSR_GS_BASE, after_gs_base);
	rdmsrl(MSR_EFER, after_efer);
	same_state = cpu == raw_smp_processor_id() && cr0 == read_cr0() &&
		     cr3 == __read_cr3() && cr4 == __read_cr4() &&
		     efer == after_efer && gs_base == after_gs_base;
	put_cpu();
	if (accepted || rejected != -EINVAL || !same_state)
		goto out;
	pr_info("LIXNU_READER_KERNEL_CALL_PASS cpu=%d text=rx direct=ro-nx control=unchanged\n",
		cpu);
	ret = 0;
out:
	vfree(args);
	return ret;
}

static void __exit reader_probe_exit(void)
{
}

module_init(reader_probe_init);
module_exit(reader_probe_exit);
MODULE_LICENSE("GPL");

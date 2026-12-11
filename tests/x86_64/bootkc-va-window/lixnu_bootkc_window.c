// SPDX-License-Identifier: GPL-2.0-only
/* Read-only observation of the active Linux kernel view in a disposable guest. */
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <asm/pgtable.h>
#include <asm/processor.h>
#include <asm/special_insns.h>

/* Page-rounded 25G342 outer segment extent from the BootKC staging plan. */
#define BOOTKC_START 0xffffff8000100000UL
#define BOOTKC_END   0xffffff8004178000UL

static int scan_bootkc_windows(void)
{
	static const unsigned long slides[] = { 0, 0x02000000, 0x06000000 };
	unsigned long control = (unsigned long)schedule;
	unsigned long root_pa, root_entry, pfn, first, end;
	const unsigned long *root, *pdpt;
	unsigned int slot, i;

	if (__read_cr4() & X86_CR4_LA57)
		return -EOPNOTSUPP;
	root_pa = read_cr3_pa();
	pfn = root_pa >> PAGE_SHIFT;
	if (!pfn_valid(pfn))
		return -EFAULT;
	root = page_address(pfn_to_page(pfn));
	if (!root)
		return -EFAULT;

	slot = pgd_index(BOOTKC_START);
	root_entry = READ_ONCE(root[slot]);
	if (!(root_entry & _PAGE_PRESENT) || (root_entry & _PAGE_PSE))
		return -EOPNOTSUPP;
	pfn = (root_entry & PTE_PFN_MASK) >> PAGE_SHIFT;
	if (!pfn_valid(pfn))
		return -EFAULT;
	pdpt = page_address(pfn_to_page(pfn));
	if (!pdpt || pgd_index(control) != slot ||
	    !(READ_ONCE(pdpt[pud_index(control)]) & _PAGE_PRESENT))
		return -EFAULT;

	for (i = 0; i < ARRAY_SIZE(slides); i++) {
		first = BOOTKC_START + slides[i];
		end = BOOTKC_END + slides[i];
		if (pgd_index(first) != slot || pgd_index(end - 1) != slot ||
		    pud_index(first) != pud_index(end - 1))
			return -EOPNOTSUPP;
		if (READ_ONCE(pdpt[pud_index(first)]))
			return -EBUSY;
	}
	if (root_pa != read_cr3_pa())
		return -EAGAIN;
	return 0;
}

static int __init bootkc_window_init(void)
{
	int ret;

	get_cpu();
	ret = scan_bootkc_windows();
	put_cpu();
	if (ret)
		pr_err("LIXNU_BOOTKC_LIVE_WINDOW_FAIL status=%d\n", ret);
	else
		pr_info("LIXNU_BOOTKC_LIVE_WINDOW_PASS windows=3 pdpt_slot=0 host_text_present=1\n");
	return ret;
}

static void __exit bootkc_window_exit(void)
{
}

module_init(bootkc_window_init);
module_exit(bootkc_window_exit);
MODULE_LICENSE("GPL");

// SPDX-License-Identifier: GPL-2.0-only
/* Cooperative BSP checkpoint for the digest-pinned 25G342 test image. */
#include <linux/mm.h>
#include <asm/pgtable.h>
#include "lixnu_bootkc_stage.h"

#define VSTART_IMAGE_VA		0xffffff8002100000UL
#define VSTART_ENTRY		0x3c6990
#define VSTART_FIRST_LIDT	0x3c6a16
#define VSTART_BOOT_IDT		0x3a000
#define VSTART_FIX_DESC		0x3b9fb0
#define VSTART_FIX_DESC_END	0x3ba07d
#define VSTART_BOOT_IDTR	0x121700
#define VSTART_BSP_GATES	32
#define VSTART_CHECKPOINT	0x4c49584e

/* mov $0x4c49584e,%eax; undo vstart's stack frame; ret. */
static const u8 checkpoint[] __initconst = {
	0xb8, 0x4e, 0x58, 0x49, 0x4c,
	0x48, 0x83, 0xc4, 0x58,
	0x5b, 0x41, 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3,
};

struct boot_idt_gate {
	u64 low;
	u64 high;
};

int __init lixnu_bootkc_prepare_vstart(u8 *mapped, const u8 *source)
{
	/* The caller has verified the complete original and rebased digests. */
	if ((unsigned long)mapped != VSTART_IMAGE_VA ||
	    memcmp(mapped + VSTART_FIRST_LIDT, source + VSTART_FIRST_LIDT, sizeof(checkpoint)))
		return -EBADMSG;
	memcpy(mapped + VSTART_FIRST_LIDT, checkpoint, sizeof(checkpoint));
	return 0;
}

void __init lixnu_bootkc_restore_vstart(u8 *direct, const u8 *source)
{
	/* The image's executable alias is gone and the direct alias is writable. */
	memcpy(direct + VSTART_FIRST_LIDT, source + VSTART_FIRST_LIDT, sizeof(checkpoint));
}

static bool __init vstart_page_access(unsigned long address, unsigned long access)
{
	const unsigned long mask = _PAGE_PRESENT | _PAGE_USER | _PAGE_RW | _PAGE_NX;
	unsigned int level;
	pte_t *pte = lookup_address(address, &level);

	return pte && level == PG_LEVEL_4K && (pte_val(*pte) & mask) == access;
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

int __init lixnu_bootkc_invoke_vstart(phys_addr_t args, unsigned long image)
{
	u32 (*vstart_prefix)(phys_addr_t) = (void *)(image + VSTART_ENTRY);
	struct boot_idt_gate *idt = (void *)(image + VSTART_BOOT_IDT);
	struct boot_idt_gate saved[VSTART_BSP_GATES];
	u32 returned;
	unsigned int i;
	int err = 0;

	if (IS_ENABLED(CONFIG_X86_KERNEL_IBT) || IS_ENABLED(CONFIG_CFI_CLANG))
		return -EOPNOTSUPP;
	if (image != VSTART_IMAGE_VA || args != 0x02000000 ||
	    !vstart_page_access(image + VSTART_ENTRY, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_FIRST_LIDT, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_FIX_DESC, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_FIX_DESC_END, _PAGE_PRESENT) ||
	    !vstart_page_access(image + VSTART_BOOT_IDTR, _PAGE_PRESENT | _PAGE_NX) ||
	    !vstart_page_access((unsigned long)idt, _PAGE_PRESENT | _PAGE_RW | _PAGE_NX) ||
	    memcmp((void *)(image + VSTART_FIRST_LIDT), checkpoint, sizeof(checkpoint)))
		return -EACCES;

	memcpy(saved, idt, sizeof(saved));
	returned = vstart_prefix(args);
	if (returned != VSTART_CHECKPOINT || !memcmp(idt, saved, sizeof(saved)))
		err = -EIO;
	for (i = 0; !err && i < ARRAY_SIZE(saved); i++)
		if (!gate_matches(&saved[i], &idt[i]))
			err = -EBADMSG;
	memcpy(idt, saved, sizeof(saved));
	if (!err)
		pr_info("LIXNU_BOOTKC_VSTART_PREFIX entry=%#lx args=%pa gates=%u checkpoint=before_lidt\n",
			image + VSTART_ENTRY, &args, VSTART_BSP_GATES);
	return err;
}

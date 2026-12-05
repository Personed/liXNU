// SPDX-License-Identifier: GPL-2.0-only
/* Cooperative BSP checkpoint for the digest-pinned 25G342 test image. */
#include <crypto/sha2.h>
#include <linux/mm.h>
#include <asm/pgtable.h>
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
#define VSTART_AFTER_ADJUST	0x3c6bfa
#define VSTART_ADJUST_RETURN	0x3c6c30
#define VSTART_NO_FILESET	0x3c6bfe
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

/* Undo the stack frame established by the unchanged vstart prologue. */
#define VSTART_RETURN_BYTES \
	0x48, 0x83, 0xc4, 0x58, \
	0x5b, 0x41, 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3

/* movabs $0xffffff8000000000,%rax; or %rax,%rbx; nop padding. */
static const u8 map_boot_args[] __initconst = {
	0x48, 0xb8, 0x00, 0x00, 0x00, 0x00, 0x80, 0xff, 0xff, 0xff,
	0x48, 0x09, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
};
static const u8 skip_serial[] __initconst = { 0x90, 0x90, 0x90, 0x90, 0x90 };
/* Save the fileset header in vstart's local, then jump to its adjustment call. */
static const u8 skip_rebase[] __initconst = {
	0x48, 0x89, 0x5d, 0xd0, 0xe9, 0x1c, 0x01, 0x00, 0x00,
};
static const u8 jump_to_return[] __initconst = { 0xeb, 0x34, 0x90, 0x90 };
static const u8 return_fileset[] __initconst = {
	0xb8, 0x01, 0x00, 0x00, 0x00, /* mov $1,%eax */
	VSTART_RETURN_BYTES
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
	{ VSTART_SERIAL_CALL, skip_serial, sizeof(skip_serial) },
	{ VSTART_AFTER_HEADER, skip_rebase, sizeof(skip_rebase) },
	{ VSTART_AFTER_ADJUST, jump_to_return, sizeof(jump_to_return) },
	{ VSTART_ADJUST_RETURN, return_fileset, sizeof(return_fileset) },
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
	unsigned int i;

	BUILD_BUG_ON(sizeof(map_boot_args) != 0x3c6a2b - VSTART_FIRST_LIDT);
	/* The caller has verified the complete original and rebased digests. */
	if ((unsigned long)mapped != VSTART_IMAGE_VA)
		return -ERANGE;
	for (i = 0; i < ARRAY_SIZE(vstart_edits); i++) {
		unsigned int offset = vstart_edits[i].offset;

		if (memcmp(mapped + offset, source + offset, vstart_edits[i].size))
			return -EBADMSG;
	}
	for (i = 0; i < ARRAY_SIZE(vstart_edits); i++)
		memcpy(mapped + vstart_edits[i].offset, vstart_edits[i].bytes, vstart_edits[i].size);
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
	const struct xnu_x86_boot_args *view = (void *)(LIXNU_BOOTKC_HIGH_ALIAS | args);
	struct boot_idt_gate *idt = (void *)(image + VSTART_BOOT_IDT);
	u64 *boot_args_slot = (void *)(image + VSTART_BOOT_ARGS_SLOT);
	u64 *physfree = (void *)(image + VSTART_PHYSFREE);
	u64 *kc_header = (void *)(image + VSTART_KC_HEADER_SLOT);
	u64 *kc_slide = (void *)(image + VSTART_KC_SLIDE_SLOT);
	u64 *kc_base = (void *)(image + VSTART_KC_BASE_SLOT);
	u64 *kc_nonlink_end = (void *)(image + VSTART_KC_NONLINK_END);
	struct boot_idt_gate saved[VSTART_BSP_GATES];
	struct vstart_fileset saved_kc;
	u64 saved_args, saved_physfree, expected_physfree, expected_header;
	u32 returned;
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
	expected_header = image + VSTART_OUTER_HEADER;
	if (view->Version != 2 || !view->Revision ||
	    view->KC_hdrs_vaddr != (expected_header & ~LIXNU_BOOTKC_HIGH_ALIAS) ||
	    READ_ONCE(*(const u64 *)(image + VSTART_KC_KIND_MAP)) != 0)
		return -ENOEXEC;
	expected_physfree = PAGE_ALIGN((u64)view->kaddr + view->ksize);

	memcpy(saved, idt, sizeof(saved));
	saved_args = READ_ONCE(*boot_args_slot);
	saved_physfree = READ_ONCE(*physfree);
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
	    READ_ONCE(*physfree) != expected_physfree || !memcmp(idt, saved, sizeof(saved)))
		err = -EIO;
	if (err)
		pr_info("LIXNU_BOOTKC_VSTART_REFUSED return=%u header=%#llx slide=%#llx base=%#llx nonlink_end=%#llx args=%#llx physfree=%#llx\n",
			returned, READ_ONCE(*kc_header), READ_ONCE(*kc_slide), READ_ONCE(*kc_base),
			READ_ONCE(*kc_nonlink_end), READ_ONCE(*boot_args_slot), READ_ONCE(*physfree));
	for (i = 0; !err && i < ARRAY_SIZE(saved); i++)
		if (!gate_matches(&saved[i], &idt[i]))
			err = -EBADMSG;
	memcpy(idt, saved, sizeof(saved));
	WRITE_ONCE(*boot_args_slot, saved_args);
	WRITE_ONCE(*physfree, saved_physfree);
	WRITE_ONCE(*kc_header, saved_kc.header);
	WRITE_ONCE(*kc_slide, saved_kc.slide);
	WRITE_ONCE(*kc_base, saved_kc.base);
	WRITE_ONCE(*kc_nonlink_end, saved_kc.nonlink_end);
	if (!err)
		pr_info("LIXNU_BOOTKC_VSTART_HANDOFF entry=%#lx args=%pa gates=%u physfree=%#llx header=%#llx slide=%#llx base=%#lx checkpoint=after_macho_adjust\n",
			image + VSTART_ENTRY, &args, VSTART_BSP_GATES, expected_physfree,
			expected_header, (u64)view->kslide, image);
	return err;
}

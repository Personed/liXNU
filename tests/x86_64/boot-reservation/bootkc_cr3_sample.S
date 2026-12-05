/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/linkage.h>
#include <asm/asm.h>
#include <asm/nospec-branch.h>

.text
.p2align 6
/* rdi: XNU root, rsi: physmap VA, rdx: HIB VA, rcx: fault VA, r8: output */
SYM_FUNC_START(lixnu_bootkc_cr3_sample)
	movq %cr3, %rax
	invlpg (%rsi)
	invlpg (%rdx)
	invlpg (%rcx)
	movq %rdi, %cr3
	movq %cr3, %r9
	movq (%rsi), %r10
	movq (%rdx), %r11
	xorl %esi, %esi
1:	movq (%rcx), %rdi
	jmp .Lreturn_to_linux
.Lfault:
	movq %cr2, %rsi
.Lreturn_to_linux:
	movq %cr3, %rdi
	movq %rax, %cr3
	movq %r9, 0(%r8)
	movq %r10, 8(%r8)
	movq %r11, 16(%r8)
	movq %rdi, 24(%r8)
	movq %rsi, 32(%r8)
	RET
	_ASM_EXTABLE(1b, .Lfault)
SYM_FUNC_END(lixnu_bootkc_cr3_sample)

.p2align 6
/* rdi: unchanged XNU tail starting with the PML4 load */
SYM_FUNC_START(lixnu_bootkc_resume_vstart)
	pushq %r12
	pushq %r13
	movq %rsp, %r13
	movq %cr3, %r12
	/* Enter the mid-function tail with vstart's normal call-site alignment. */
	andq $-16, %rsp
	subq $8, %rsp
	CALL_NOSPEC rdi
	movq %cr3, %rax
	movq %r12, %cr3
	movq %r13, %rsp
	popq %r13
	popq %r12
	RET
SYM_FUNC_END(lixnu_bootkc_resume_vstart)

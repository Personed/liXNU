/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/linkage.h>
#include <asm/asm.h>
#include <asm/msr-index.h>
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
	pushq %rbp
	movq %rsp, %rbp
	pushq %r12
	movq %cr3, %r12
	/* Enter the mid-function tail with vstart's normal call-site alignment. */
	andq $-16, %rsp
	subq $8, %rsp
	CALL_NOSPEC rdi
	movq %cr3, %rax
	movq %r12, %cr3
	leaq -8(%rbp), %rsp
	popq %r12
	popq %rbp
	RET
SYM_FUNC_END(lixnu_bootkc_resume_vstart)

.p2align 6
/* rdi: root, rsi: cpu_data, rdx: cpu_desc_load, rcx: bootkc_desc_switch */
SYM_FUNC_START(lixnu_bootkc_activate_cpu)
	pushq %rbp
	movq %rsp, %rbp
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
	/* Linux guarantees eight-byte alignment, while the XNU call needs 16. */
	andq $-16, %rsp
	movq %rcx, %r14
	movq %rdx, %r13
	movq %cr3, %r12
	movq %rdi, %cr3
	movq %rsi, %rdi
	CALL_NOSPEC r13

	/* Sample XNU's active state before any Linux C code can run. */
	sidt 72(%r14)
	sgdt 82(%r14)
	str 92(%r14)
	sldt 94(%r14)
	movl $MSR_GS_BASE, %ecx
	rdmsr
	movl %eax, 56(%r14)
	movl %edx, 60(%r14)
	movl $MSR_KERNEL_GS_BASE, %ecx
	rdmsr
	movl %eax, 64(%r14)
	movl %edx, 68(%r14)
	movq %cr3, %r15

	/* LTR marks the private GDT copy busy, leaving Linux's GDT intact. */
	movl 48(%r14), %eax
	movl 52(%r14), %edx
	wrmsr
	movl $MSR_GS_BASE, %ecx
	movl 40(%r14), %eax
	movl 44(%r14), %edx
	wrmsr
	lgdt 20(%r14)
	lldt 32(%r14)
	ltr 30(%r14)
	lgdt 10(%r14)
	lidt 0(%r14)
	movq %r12, %cr3
	movq %r15, %rax
	leaq -32(%rbp), %rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rbp
	RET
SYM_FUNC_END(lixnu_bootkc_activate_cpu)

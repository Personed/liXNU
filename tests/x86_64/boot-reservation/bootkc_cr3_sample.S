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
/* rdi: root, rsi: cpu_data, rdx: cpu_desc_load, rcx: state, r8: cpu_syscall_init */
SYM_FUNC_START(lixnu_bootkc_activate_cpu)
	pushq %rbp
	movq %rsp, %rbp
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
	pushq %rbx
	/* Linux guarantees eight-byte alignment, while the XNU call needs 16. */
	andq $-16, %rsp
	movq %rcx, %r14
	movq %rdx, %r13
	movq %r8, %r15
	movq %cr3, %r12
	movq %rdi, %cr3
	movq %rsi, %rdi
	CALL_NOSPEC r13
	CALL_NOSPEC r15

	/* The native vstart exit and wrapper hand off to the XNU boot stack. */
	leaq .Lfrom_i386_init(%rip), %r13
	movq %rbp, %r15
	movq 264(%r14), %rax
	subq $8, %rsp
	CALL_NOSPEC rax
.Lfrom_i386_init:
	/* The checkpoint passes its frame pointer in r10 before unwinding. */
	movq %rsp, 272(%r14)
	movq %r10, 280(%r14)
	movq %r15, %rbp
	leaq -40(%rbp), %rsp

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

	/* Read each XNU entry MSR and restore the corresponding Linux value. */
	leaq 96(%r14), %r8
	leaq 264(%r14), %r9
.Lrestore_syscall_msrs:
	movl 0(%r8), %ecx
	rdmsr
	movl %eax, 16(%r8)
	movl %edx, 20(%r8)
	cmpl 8(%r8), %eax
	jne .Lwrite_linux_msr
	cmpl 12(%r8), %edx
	je .Lnext_syscall_msr
.Lwrite_linux_msr:
	movl 8(%r8), %eax
	movl 12(%r8), %edx
	wrmsr
.Lnext_syscall_msr:
	addq $24, %r8
	cmpq %r9, %r8
	jne .Lrestore_syscall_msrs

	/* LTR marks the private GDT copy busy, leaving Linux's GDT intact. */
	movl $MSR_KERNEL_GS_BASE, %ecx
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
	popq %rbx
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rbp
	RET
SYM_FUNC_END(lixnu_bootkc_activate_cpu)

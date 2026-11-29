/* SPDX-License-Identifier: GPL-2.0-only */
/* Synthetic x86_64 user program copied into one guest-physical page. */
	.section .rodata, "a"
	.balign 16
	.globl fdrt_user_prog, fdrt_user_after_getpid, fdrt_user_abi_sync, fdrt_user_nofsgs
	.globl fdrt_user_spin, fdrt_user_spin_end, fdrt_user_spin_only, fdrt_user_spin_only_loop, fdrt_user_spin_only_end
	.globl fdrt_user_ud2, fdrt_user_ud2_fault, fdrt_user_end
fdrt_user_prog:
	movq	$39, %rax		/* getpid: must trap */
	movq	$-1, %rdx		/* would otherwise be an seL4 syscall number */
	syscall
fdrt_user_after_getpid:
	movq	%rax, %r15		/* preserve the synthetic getpid result */
	movl	$7, %eax		/* CPUID.(EAX=7,ECX=0):EBX.bit0 = FSGSBASE */
	xorl	%ecx, %ecx
	cpuid
	testl	$1, %ebx
	jz	fdrt_user_nofsgs
	movq	$0x600000, %r13		/* shared page */
	movq	%xmm0, %r8		/* supervisor-written FPU state evidence */
	movq	%r8, 16(%r13)
	fnstcw	48(%r13)		/* supervisor-written x87 control evidence */
	movw	$0x037e, 56(%r13)
	fldcw	56(%r13)		/* user-written x87 control evidence */
	rdfsbase %r8			/* supervisor-written fs/gs evidence */
	rdgsbase %r9
	movq	%r8, 24(%r13)
	movq	%r9, 32(%r13)
	movq	$0x603000, %r8		/* user-written fs/gs evidence */
	wrfsbase %r8
	movq	$0x604000, %r9
	wrgsbase %r9
	movabsq	$0x1122334455667788, %rax
	movq	%rax, %xmm1		/* user-written FPU state evidence */
	movq	$39, %rax		/* synchronization syscall */
	syscall
fdrt_user_abi_sync:
	movq	$1, 8(%r13)		/* rendezvous: the resumed user is spinning */
fdrt_user_spin:
1:	movq	(%r13), %r12		/* release flag written after preempt */
	testq	%r12, %r12
	jnz	2f
	incq	64(%r13)		/* heartbeat proves the user is inside this loop */
	jmp	1b
2:
fdrt_user_spin_end:
	movq	$0x500000, %rbx		/* read-only zero page: write-protection fault */
	movq	$1, %rcx
	movq	%rcx, (%rbx)		/* supervisor restores write permission */
	movq	(%rbx), %rcx		/* one only if the faulting write really reran */
	decq	%rcx			/* zero only if both faulting write and load reran */
	movq	%r15, %rdi		/* exit(saved getpid return value) */
	addq	%rcx, %rdi		/* zero only if the faulting load really reran */
	movq	$60, %rax
	syscall
1:	jmp	1b
fdrt_user_spin_only:
	movq	$0x600000, %r13		/* shared page */
	movq	$1, 8(%r13)		/* rendezvous: the user is spinning */
fdrt_user_spin_only_loop:
1:	movq	(%r13), %r12		/* release flag written by the supervisor */
	cmpq	$2, %r12		/* 2: enter a controlled fatal fault */
	je	fdrt_user_ud2_fault
	testq	%r12, %r12
	jnz	2f
	incq	64(%r13)		/* heartbeat proves the user is inside this loop */
	jmp	1b
2:
fdrt_user_spin_only_end:
	movq	80(%r13), %rdi		/* exit(supervisor-chosen domain magic) */
	movq	$60, %rax
	syscall
3:	jmp	3b
fdrt_user_ud2:
	movabsq	$0x4644525445584158, %rax
	movabsq	$0x4644525445584449, %rdi
fdrt_user_ud2_fault:
	ud2				/* controlled synchronous user exception */
fdrt_user_nofsgs:
	movq	$999, %rax		/* explicit harness failure if FSGSBASE is absent */
	movq	$1, %rdi
	syscall
2:	jmp	2b
fdrt_user_end:

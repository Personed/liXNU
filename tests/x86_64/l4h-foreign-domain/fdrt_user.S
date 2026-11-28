/* SPDX-License-Identifier: GPL-2.0-only */
/* Synthetic x86_64 user program copied into one guest-physical page. */
	.section .rodata, "a"
	.balign 16
	.globl fdrt_user_prog, fdrt_user_after_getpid, fdrt_user_spin, fdrt_user_spin_end, fdrt_user_end
fdrt_user_prog:
	movq	$39, %rax		/* getpid: must trap */
	movq	$-1, %rdx		/* would otherwise be an seL4 syscall number */
	syscall
fdrt_user_after_getpid:
	movq	$0x600000, %r13		/* shared page: release at 0, spinning at 8 */
	movq	$1, 8(%r13)		/* rendezvous: the resumed user is spinning */
fdrt_user_spin:
1:	incq	16(%r13)		/* spin counter: proves execution after the signal */
	movq	(%r13), %r12		/* release flag written after preempt */
	testq	%r12, %r12
	jz	1b
fdrt_user_spin_end:
	movq	$0x500000, %rbx		/* deliberately unmapped: VM fault */
	movq	(%rbx), %rcx		/* zero page is mapped by the supervisor */
	movq	%rax, %rdi		/* exit(resumed getpid return value) */
	addq	%rcx, %rdi		/* zero only if the faulting load really reran */
	movq	$60, %rax
	syscall
1:	jmp	1b
fdrt_user_end:

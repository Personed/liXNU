/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/errno.h>
#include <linux/linkage.h>
#include <asm/asm.h>
#include <asm/ibt.h>

#include "cr3_switch_layout.h"

.text
/* rdi, rsi: private CR3s, rdx: common alias, ecx: abort, r8: result buffer */
SYM_FUNC_START(x86_cr3_switch_pair)
	ENDBR
	pushq %r12
	pushq %r13
	/* Discard any local translation of the otherwise absent alias. */
	invlpg (%rdx)
	movq %cr3, %r9
	xorl %r10d, %r10d
	xorl %r11d, %r11d
	xorl %r13d, %r13d
	movl $-EIO, %eax
	movq %rdi, %cr3
	movq %cr3, %r12
	cmpq %rdi, %r12
	jne .Lrestore
	/* Warm the non-global translation, then let the CR3 load invalidate it. */
	movq (%rdx), %r10
	movq %rsi, %cr3
	movq %cr3, %r13
	cmpq %rsi, %r13
	jne .Lrestore
	movq (%rdx), %r11
	xorl %eax, %eax
	testb %cl, %cl
	je .Lrestore
	movl $-ECANCELED, %eax
.Lrestore:
	movq %r9, %cr3
	movq %cr3, %rdi
	movq %r9, CR3_SWITCH_BEFORE(%r8)
	movq %r12, CR3_SWITCH_FIRST_ROOT(%r8)
	movq %r13, CR3_SWITCH_SECOND_ROOT(%r8)
	movq %rdi, CR3_SWITCH_AFTER(%r8)
	movq %r10, CR3_SWITCH_FIRST_VALUE(%r8)
	movq %r11, CR3_SWITCH_SECOND_VALUE(%r8)
	popq %r13
	popq %r12
	RET
SYM_FUNC_END(x86_cr3_switch_pair)

/* rdi: private CR3, rsi: absent VA, rdx: observation buffer */
SYM_FUNC_START(x86_cr3_fault_private)
	ENDBR
	movq %rdx, %r8
	movq %cr3, %r9
	/* Remove any stale translation before entering the private root. */
	invlpg (%rsi)
	movq %rdi, %cr3
	movq %cr3, %r10
	movl $-EIO, %eax
	cmpq %rdi, %r10
	jne .Lfault_capture
1:
	movq (%rsi), %rax
	jmp .Lfault_capture
.Lfault_fixup:
	movl $-EFAULT, %eax
.Lfault_capture:
	movq %cr3, %r10
	movq %cr2, %rcx
	movq %r9, %cr3
	movq %cr3, %r11
	movq %r9, CR3_SWITCH_FAULT_BEFORE(%r8)
	movq %r10, CR3_SWITCH_FAULT_ROOT(%r8)
	movq %rcx, CR3_SWITCH_FAULT_CR2(%r8)
	movq %r11, CR3_SWITCH_FAULT_AFTER(%r8)
	movq %rsi, CR3_SWITCH_FAULT_ADDR(%r8)
	RET
	_ASM_EXTABLE(1b, .Lfault_fixup)
SYM_FUNC_END(x86_cr3_fault_private)

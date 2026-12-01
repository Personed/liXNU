/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/linkage.h>

.text

SYM_FUNC_START(lixnu_mediation_trigger_page_fault)
	xorl %eax, %eax
	.globl lixnu_mediation_page_fault_rip
lixnu_mediation_page_fault_rip:
	movq (%rax), %rax
	.globl lixnu_mediation_page_fault_resume
lixnu_mediation_page_fault_resume:
	ret
SYM_FUNC_END(lixnu_mediation_trigger_page_fault)

SYM_FUNC_START(lixnu_mediation_trigger_general_protection)
	movabsq $0x0100000000000000, %rax
	.globl lixnu_mediation_general_protection_rip
lixnu_mediation_general_protection_rip:
	movq (%rax), %rax
	.globl lixnu_mediation_general_protection_resume
lixnu_mediation_general_protection_resume:
	ret
SYM_FUNC_END(lixnu_mediation_trigger_general_protection)

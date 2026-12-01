// SPDX-License-Identifier: GPL-2.0-only
/* Test-only callbacks for the disposable Linux 6.12 mediation patch. */
#include <linux/errno.h>
#include <linux/bitops.h>
#include <linux/irqflags.h>
#include <linux/module.h>
#include <linux/percpu.h>
#include <linux/preempt.h>
#include <linux/string.h>
#include <asm/ptrace.h>
#include <asm/trapnr.h>

#include <linux/lixnu_test_mediation.h>
#include "lixnu_test_mediation_uapi.h"

#define PF_ERROR_BITS (BIT(0) | BIT(1) | BIT(2))

struct expected_fault {
	unsigned long armed;
	unsigned long vector;
	unsigned long fault_ip;
	unsigned long resume_ip;
	unsigned long expected_address;
	unsigned long error_code;
	unsigned long observed_address;
	unsigned long seen;
	unsigned long matched;
};

static DEFINE_PER_CPU(struct expected_fault, expected_fault);

extern unsigned long lixnu_mediation_trigger_page_fault(void);
extern unsigned long lixnu_mediation_trigger_general_protection(void);
extern char lixnu_mediation_page_fault_rip[];
extern char lixnu_mediation_page_fault_resume[];
extern char lixnu_mediation_general_protection_rip[];
extern char lixnu_mediation_general_protection_resume[];

static bool lixnu_mediation_syscall(struct pt_regs *regs)
{
	if (regs->di != LIXNU_TEST_MEDIATION_ARG1 ||
	    regs->si != LIXNU_TEST_MEDIATION_ARG2 ||
	    regs->dx != LIXNU_TEST_MEDIATION_ARG3)
		return false;

	regs->ax = LIXNU_TEST_MEDIATION_RETURN_RAX;
	regs->dx = LIXNU_TEST_MEDIATION_RETURN_RDX;
	return true;
}

static bool lixnu_mediation_exception(struct pt_regs *regs, unsigned int vector,
				     unsigned long error_code,
				     unsigned long address)
{
	struct expected_fault *expected = this_cpu_ptr(&expected_fault);

	if (!READ_ONCE(expected->armed) ||
	    vector != READ_ONCE(expected->vector))
		return false;

	/* Do not redirect unrelated Linux faults while the probe is armed. */
	if (regs->ip != READ_ONCE(expected->fault_ip))
		return false;

	if (vector == X86_TRAP_PF) {
		if (address != READ_ONCE(expected->expected_address) ||
		    (error_code & PF_ERROR_BITS))
			return false;
	} else if (error_code != 0) {
		return false;
	}

	WRITE_ONCE(expected->error_code, error_code);
	WRITE_ONCE(expected->observed_address, address);
	WRITE_ONCE(expected->matched, 1);
	WRITE_ONCE(expected->seen, 1);
	regs->ip = READ_ONCE(expected->resume_ip);
	regs->ax = LIXNU_TEST_MEDIATION_FAULT_RETURN;
	return true;
}

static const struct lixnu_test_mediation_ops mediation_ops = {
	.syscall = lixnu_mediation_syscall,
	.exception = lixnu_mediation_exception,
};

static int run_fault(unsigned int vector, unsigned long (*trigger)(void),
		     unsigned long fault_ip, unsigned long resume_ip,
		     unsigned long expected_address)
{
	struct expected_fault *expected;
	unsigned long flags, result, error_code, observed_address;
	bool seen, matched;

	preempt_disable();
	local_irq_save(flags);
	expected = this_cpu_ptr(&expected_fault);
	memset(expected, 0, sizeof(*expected));
	expected->vector = vector;
	expected->fault_ip = fault_ip;
	expected->resume_ip = resume_ip;
	expected->expected_address = expected_address;
	WRITE_ONCE(expected->armed, 1);
	result = trigger();
	WRITE_ONCE(expected->armed, 0);
	seen = READ_ONCE(expected->seen);
	matched = READ_ONCE(expected->matched);
	error_code = READ_ONCE(expected->error_code);
	observed_address = READ_ONCE(expected->observed_address);
	local_irq_restore(flags);
	preempt_enable();

	if (!seen || !matched || result != LIXNU_TEST_MEDIATION_FAULT_RETURN) {
		pr_err("lixnu-test-mediation: vector=%u seen=%u matched=%u result=%#lx error=%#lx address=%#lx\n",
		       vector, seen, matched, result, error_code, observed_address);
		return -EIO;
	}
	pr_info("lixnu-test-mediation: vector=%u fault_rip=%px error=%#lx address=%#lx recovered=1\n",
		vector, (void *)fault_ip, error_code, observed_address);
	return 0;
}

static int __init lixnu_mediation_probe_init(void)
{
	int error;

	error = lixnu_test_mediation_register(&mediation_ops);
	if (error)
		return error;

	error = run_fault(X86_TRAP_PF, lixnu_mediation_trigger_page_fault,
			  (unsigned long)lixnu_mediation_page_fault_rip,
			  (unsigned long)lixnu_mediation_page_fault_resume, 0);
	if (error)
		goto unregister;

	error = run_fault(X86_TRAP_GP, lixnu_mediation_trigger_general_protection,
			  (unsigned long)lixnu_mediation_general_protection_rip,
			  (unsigned long)lixnu_mediation_general_protection_resume, 0);
	if (error)
		goto unregister;

	pr_info("LIXNU_TEST_MEDIATION_MODULE_PASS syscall=#%lu pf=14 gp=13\n",
		LIXNU_TEST_MEDIATION_SYSCALL_NR);
	return 0;

unregister:
	lixnu_test_mediation_unregister(&mediation_ops);
	return error;
}

static void __exit lixnu_mediation_probe_exit(void)
{
	int error = lixnu_test_mediation_unregister(&mediation_ops);

	if (error)
		pr_err("lixnu-test-mediation: unregister failed: %d\n", error);
	else
		pr_info("LIXNU_TEST_MEDIATION_MODULE_UNLOADED\n");
}

module_init(lixnu_mediation_probe_init);
module_exit(lixnu_mediation_probe_exit);
MODULE_DESCRIPTION("Disposable Linux mediation-hook proof; does not execute XNU");
MODULE_LICENSE("GPL");

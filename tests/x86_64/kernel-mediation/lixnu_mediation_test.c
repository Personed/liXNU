// SPDX-License-Identifier: GPL-2.0-only
/* Test-only callbacks for the disposable Linux 6.12 mediation patch. */
#include <linux/errno.h>
#include <linux/bitops.h>
#include <linux/fs.h>
#include <linux/irqflags.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/module.h>
#include <linux/percpu.h>
#include <linux/preempt.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/uaccess.h>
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
	unsigned long recovered;
};

static DEFINE_PER_CPU(struct expected_fault, expected_fault);

extern unsigned long lixnu_mediation_trigger_page_fault(void);
extern unsigned long lixnu_mediation_trigger_general_protection(void);
extern char lixnu_mediation_page_fault_rip[];
extern char lixnu_mediation_page_fault_resume[];
extern char lixnu_mediation_general_protection_rip[];
extern char lixnu_mediation_general_protection_resume[];

struct lixnu_mediation_file_state {
	struct mutex lock;
	struct lixnu_test_mediation_owner_token owner;
	bool has_owner;
};

static int lixnu_mediation_open(struct inode *inode, struct file *file)
{
	struct lixnu_mediation_file_state *state;

	state = kzalloc(sizeof(*state), GFP_KERNEL);
	if (!state)
		return -ENOMEM;
	mutex_init(&state->lock);
	file->private_data = state;
	return 0;
}

static int lixnu_mediation_release_file(struct inode *inode, struct file *file)
{
	struct lixnu_mediation_file_state *state = file->private_data;
	int error = 0;

	if (!state)
		return 0;
	mutex_lock(&state->lock);
	if (state->has_owner) {
		error = lixnu_test_mediation_revoke_owner(&state->owner);
		if (error && error != -ESTALE) {
			__module_get(THIS_MODULE);
			pr_emerg("lixnu-test-mediation: owner cleanup failed; pinning module (%d)\n",
				 error);
		} else {
			state->has_owner = false;
		}
		if (error)
			pr_err("lixnu-test-mediation: owner close cleanup failed: %d\n",
			       error);
	}
	mutex_unlock(&state->lock);
	kfree(state);
	return error;
}

static long lixnu_mediation_ioctl(struct file *file, unsigned int command,
				  unsigned long argument)
{
	struct lixnu_mediation_file_state *state = file->private_data;
	struct lixnu_test_mediation_owner_token owner;
	void __user *user_owner = (void __user *)argument;
	int error;

	if (!state)
		return -EINVAL;
	if (command != LIXNU_TEST_MEDIATION_IOCTL_CLAIM &&
	    command != LIXNU_TEST_MEDIATION_IOCTL_RELEASE)
		return -ENOTTY;
	if (copy_from_user(&owner, user_owner, sizeof(owner)))
		return -EFAULT;

	mutex_lock(&state->lock);
	if (command == LIXNU_TEST_MEDIATION_IOCTL_CLAIM) {
		if (owner.version != LIXNU_TEST_MEDIATION_OWNER_VERSION ||
		    owner.cpu != LIXNU_TEST_MEDIATION_OWNER_ANY_CPU ||
		    owner.generation)
			error = -EPROTO;
		else if (state->has_owner)
			error = -EBUSY;
		else {
			error = lixnu_test_mediation_claim_current(&owner);
			if (!error) {
				state->owner = owner;
				state->has_owner = true;
				if (copy_to_user(user_owner, &owner, sizeof(owner))) {
					error = lixnu_test_mediation_revoke_owner(&owner);
					if (!error || error == -ESTALE) {
						state->has_owner = false;
						error = -EFAULT;
					}
				}
			}
		}
	} else {
		error = lixnu_test_mediation_release_current(&owner);
		if (!error && state->has_owner &&
		    state->owner.generation == owner.generation)
			state->has_owner = false;
	}
	mutex_unlock(&state->lock);
	return error;
}

static const struct file_operations lixnu_mediation_fops = {
	.owner = THIS_MODULE,
	.open = lixnu_mediation_open,
	.release = lixnu_mediation_release_file,
	.unlocked_ioctl = lixnu_mediation_ioctl,
	.llseek = noop_llseek,
};

static struct miscdevice lixnu_mediation_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "lixnu_test_mediation",
	.fops = &lixnu_mediation_fops,
};

static int release_owner_token(
	const struct lixnu_test_mediation_owner_token *owner)
{
	int error, revoke_error;

	error = lixnu_test_mediation_release_current(owner);
	if (!error || error == -ESTALE)
		return error;

	revoke_error = lixnu_test_mediation_revoke_owner(owner);
	if (!revoke_error || revoke_error == -ESTALE) {
		pr_err("lixnu-test-mediation: release failed (%d); revoke cleared token\n",
		       error);
		return error;
	}

	pr_emerg("lixnu-test-mediation: release (%d) and revoke (%d) failed\n",
		 error, revoke_error);
	return revoke_error;
}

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
	WRITE_ONCE(expected->recovered, 1);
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
	struct lixnu_test_mediation_owner_token owner = {
		.version = LIXNU_TEST_MEDIATION_OWNER_VERSION,
		.cpu = LIXNU_TEST_MEDIATION_OWNER_ANY_CPU,
	};
	unsigned long flags, result, error_code, observed_address;
	unsigned int cpu;
	bool recovered;
	int error;

	cpu = get_cpu();
	error = lixnu_test_mediation_claim_current(&owner);
	if (error) {
		put_cpu();
		return error;
	}
	if (owner.cpu != cpu) {
		put_cpu();
		error = release_owner_token(&owner);
		if (error && error != -ESTALE)
			pr_emerg("lixnu-test-mediation: failed to clear mismatched owner: %d\n",
				 error);
		return -EXDEV;
	}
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
	recovered = READ_ONCE(expected->recovered);
	error_code = READ_ONCE(expected->error_code);
	observed_address = READ_ONCE(expected->observed_address);
	local_irq_restore(flags);
	preempt_enable();
	put_cpu();
	error = release_owner_token(&owner);
	if (error) {
		pr_err("lixnu-test-mediation: owner release failed: %d\n", error);
		return error;
	}

	if (!recovered || result != LIXNU_TEST_MEDIATION_FAULT_RETURN) {
		pr_err("lixnu-test-mediation: vector=%u recovered=%u result=%#lx error=%#lx address=%#lx\n",
		       vector, recovered, result, error_code, observed_address);
		return -EIO;
	}
	pr_info("lixnu-test-mediation: vector=%u fault_rip=%px error=%#lx address=%#lx recovered=1 owner_cpu=%u generation=%llu\n",
		vector, (void *)fault_ip, error_code, observed_address, owner.cpu,
		(unsigned long long)owner.generation);
	return 0;
}

static int __init lixnu_mediation_probe_init(void)
{
	int error, unregister_error;

	error = lixnu_test_mediation_register(&mediation_ops);
	if (error)
		return error;
	error = misc_register(&lixnu_mediation_device);
	if (error)
		goto unregister;

	error = run_fault(X86_TRAP_PF, lixnu_mediation_trigger_page_fault,
			  (unsigned long)lixnu_mediation_page_fault_rip,
			  (unsigned long)lixnu_mediation_page_fault_resume, 0);
	if (error)
		goto deregister;

	error = run_fault(X86_TRAP_GP, lixnu_mediation_trigger_general_protection,
			  (unsigned long)lixnu_mediation_general_protection_rip,
			  (unsigned long)lixnu_mediation_general_protection_resume, 0);
	if (error)
		goto deregister;

	pr_info("LIXNU_TEST_MEDIATION_MODULE_PASS syscall=#%lu pf=14 gp=13\n",
		LIXNU_TEST_MEDIATION_SYSCALL_NR);
	return 0;

deregister:
	misc_deregister(&lixnu_mediation_device);
unregister:
	unregister_error = lixnu_test_mediation_unregister(&mediation_ops);
	if (unregister_error) {
		/* Keep any still-published callback text resident on init failure. */
		__module_get(THIS_MODULE);
		pr_emerg("lixnu-test-mediation: unregister after init error failed (%d); pinning module\n",
			 unregister_error);
		return 0;
	}
	return error;
}

static void __exit lixnu_mediation_probe_exit(void)
{
	int error;

	misc_deregister(&lixnu_mediation_device);
	error = lixnu_test_mediation_unregister(&mediation_ops);

	if (error)
		pr_err("lixnu-test-mediation: unregister failed: %d\n", error);
	else
		pr_info("LIXNU_TEST_MEDIATION_MODULE_UNLOADED\n");
}

module_init(lixnu_mediation_probe_init);
module_exit(lixnu_mediation_probe_exit);
MODULE_DESCRIPTION("Disposable Linux mediation-hook proof; does not execute XNU");
MODULE_LICENSE("GPL");

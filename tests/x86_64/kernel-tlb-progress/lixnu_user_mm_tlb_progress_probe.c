// SPDX-License-Identifier: GPL-2.0-only
/*
 * Disposable Linux user-mm TLB progress probe. The ioctl runs in a user task
 * that keeps its mm active while local interrupts are masked. It does not
 * execute XNU and is intended only for the QEMU test guest.
 */
#include <linux/atomic.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/irqflags.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/preempt.h>
#include <linux/sched.h>
#include <linux/smp.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>
#include <asm/apic.h>
#include <asm/apicdef.h>
#include <asm/irq_vectors.h>

#include "lixnu_user_mm_tlb_progress_abi.h"

#define USER_MM_IRQ_OFF_WINDOW_NS 100000000ULL
#define USER_MM_WAIT_TIMEOUT_NS 5000000000ULL

extern atomic_t lixnu_test_tlb_progress_armed;
extern atomic_t lixnu_test_tlb_progress_owner_pid;
extern atomic_t lixnu_test_tlb_progress_flush_entered;
extern atomic_t lixnu_test_tlb_progress_freed_tables;
extern atomic_t lixnu_test_tlb_progress_observed_freed_tables;

struct lixnu_user_mm_tlb_runtime {
	atomic_t active;
	atomic_t target_ready;
	atomic_t irq_off;
	atomic_t owner_started;
	atomic_t call_ipi_vector;
	atomic_t target_done;
	atomic_t target_error;
	atomic_t owner_cpu;
	atomic_t target_cpu;
	u64 irq_off_window_ns;
	u64 irq_off_window_end_monotonic_ns;
};

static struct lixnu_user_mm_tlb_runtime lixnu_user_mm_tlb_state;

static bool lixnu_user_mm_tlb_vector_pending(unsigned int vector)
{
	struct apic *local_apic = READ_ONCE(apic);
	u32 irr;

	if (!local_apic || !local_apic->read)
		return false;
	irr = local_apic->read(APIC_IRR + (vector / 32 * 0x10));
	return !!(irr & (1U << (vector % 32)));
}

static unsigned int lixnu_user_mm_tlb_call_ipi_pending(void)
{
	if (lixnu_user_mm_tlb_vector_pending(CALL_FUNCTION_SINGLE_VECTOR))
		return CALL_FUNCTION_SINGLE_VECTOR;
	if (lixnu_user_mm_tlb_vector_pending(CALL_FUNCTION_VECTOR))
		return CALL_FUNCTION_VECTOR;
	return 0;
}

static void lixnu_user_mm_tlb_reset(void)
{
	atomic_set_release(&lixnu_test_tlb_progress_armed, 0);
	atomic_set_release(&lixnu_test_tlb_progress_owner_pid, -1);
	atomic_set(&lixnu_test_tlb_progress_flush_entered, 0);
	atomic_set_release(&lixnu_test_tlb_progress_freed_tables, -1);
	atomic_set_release(&lixnu_test_tlb_progress_observed_freed_tables, -1);
	atomic_set(&lixnu_user_mm_tlb_state.target_ready, 0);
	atomic_set(&lixnu_user_mm_tlb_state.irq_off, 0);
	atomic_set(&lixnu_user_mm_tlb_state.owner_started, 0);
	atomic_set(&lixnu_user_mm_tlb_state.call_ipi_vector, 0);
	atomic_set(&lixnu_user_mm_tlb_state.target_done, 0);
	atomic_set(&lixnu_user_mm_tlb_state.target_error, 0);
	atomic_set(&lixnu_user_mm_tlb_state.owner_cpu, -1);
	atomic_set(&lixnu_user_mm_tlb_state.target_cpu, -1);
	WRITE_ONCE(lixnu_user_mm_tlb_state.irq_off_window_ns, 0);
	WRITE_ONCE(lixnu_user_mm_tlb_state.irq_off_window_end_monotonic_ns, 0);
}

static long lixnu_user_mm_tlb_target(void __user *argument)
{
	struct lixnu_user_mm_tlb_request request;
	unsigned long flags;
	u64 timeout_ns, start_ns;
	unsigned int vector = 0;
	u8 probe_byte;
	int cpu, error = 0;
	bool irqs_saved = false;

	if (copy_from_user(&request, argument, sizeof(request)))
		return -EFAULT;
	if (!current->mm || !request.address ||
	    !request.owner_pid || request.owner_cpu == request.target_cpu)
		return -EINVAL;
	if (get_user(probe_byte, (u8 __user *)(unsigned long)request.address))
		return -EFAULT;
	(void)probe_byte;
	if (atomic_cmpxchg(&lixnu_user_mm_tlb_state.active, 0, 1))
		return -EBUSY;

	preempt_disable();
	cpu = smp_processor_id();
	atomic_set(&lixnu_user_mm_tlb_state.owner_cpu, request.owner_cpu);
	atomic_set(&lixnu_user_mm_tlb_state.target_cpu, cpu);
	if (cpu != request.target_cpu) {
		error = -EXDEV;
		goto out;
	}
	atomic_set(&lixnu_test_tlb_progress_flush_entered, 0);
	atomic_set_release(&lixnu_test_tlb_progress_observed_freed_tables, -1);
	atomic_set_release(&lixnu_test_tlb_progress_owner_pid,
			   request.owner_pid);
	atomic_set_release(&lixnu_test_tlb_progress_armed, 1);

	local_irq_save(flags);
	irqs_saved = true;
	atomic_set_release(&lixnu_user_mm_tlb_state.irq_off, 1);
	atomic_set_release(&lixnu_user_mm_tlb_state.target_ready, 1);
	timeout_ns = ktime_get_ns() + USER_MM_WAIT_TIMEOUT_NS;
	while (!atomic_read_acquire(&lixnu_user_mm_tlb_state.owner_started)) {
		if (ktime_get_ns() >= timeout_ns) {
			error = -ETIMEDOUT;
			goto out;
		}
		cpu_relax();
	}

	timeout_ns = ktime_get_ns() + USER_MM_WAIT_TIMEOUT_NS;
	while (!atomic_read_acquire(&lixnu_test_tlb_progress_flush_entered)) {
		if (ktime_get_ns() >= timeout_ns) {
			error = -ETIMEDOUT;
			goto out;
		}
		cpu_relax();
	}

	timeout_ns = ktime_get_ns() + USER_MM_WAIT_TIMEOUT_NS;
	while (!(vector = lixnu_user_mm_tlb_call_ipi_pending())) {
		if (ktime_get_ns() >= timeout_ns) {
			error = -ETIMEDOUT;
			goto out;
		}
		cpu_relax();
	}
	atomic_set(&lixnu_user_mm_tlb_state.call_ipi_vector, vector);
	start_ns = ktime_get_ns();
	while (ktime_get_ns() - start_ns < USER_MM_IRQ_OFF_WINDOW_NS)
		cpu_relax();
	{
		u64 end_ns = ktime_get_ns();

		WRITE_ONCE(lixnu_user_mm_tlb_state.irq_off_window_ns,
			   end_ns - start_ns);
		WRITE_ONCE(lixnu_user_mm_tlb_state.irq_off_window_end_monotonic_ns,
			   end_ns);
	}

out:
	if (irqs_saved)
		local_irq_restore(flags);
	atomic_set_release(&lixnu_test_tlb_progress_armed, 0);
	atomic_set_release(&lixnu_test_tlb_progress_owner_pid, -1);
	atomic_set(&lixnu_user_mm_tlb_state.target_error, error);
	atomic_set(&lixnu_user_mm_tlb_state.irq_off, 0);
	atomic_set_release(&lixnu_user_mm_tlb_state.target_done, 1);
	preempt_enable();
	atomic_set(&lixnu_user_mm_tlb_state.active, 0);
	return error;
}

static long lixnu_user_mm_tlb_ioctl(struct file *file, unsigned int command,
				    unsigned long argument)
{
	struct lixnu_user_mm_tlb_status status = { 0 };
	int cpu, error;

	(void)file;
	switch (command) {
	case LIXNU_USER_MM_TLB_RESET:
		if (atomic_read(&lixnu_user_mm_tlb_state.active))
			return -EBUSY;
		lixnu_user_mm_tlb_reset();
		return 0;
	case LIXNU_USER_MM_TLB_START_OWNER:
		if (!atomic_read_acquire(&lixnu_user_mm_tlb_state.target_ready) ||
		    !atomic_read_acquire(&lixnu_user_mm_tlb_state.irq_off))
			return -EAGAIN;
		cpu = get_cpu();
		if (cpu != atomic_read(&lixnu_user_mm_tlb_state.owner_cpu)) {
			put_cpu();
			return -EXDEV;
		}
		atomic_set_release(&lixnu_user_mm_tlb_state.owner_started, 1);
		put_cpu();
		return 0;
	case LIXNU_USER_MM_TLB_GET_STATUS:
		status.target_ready = atomic_read(&lixnu_user_mm_tlb_state.target_ready);
		status.irq_off = atomic_read(&lixnu_user_mm_tlb_state.irq_off);
		status.owner_started = atomic_read(&lixnu_user_mm_tlb_state.owner_started);
		status.call_ipi_vector = atomic_read(&lixnu_user_mm_tlb_state.call_ipi_vector);
		status.target_done = atomic_read(&lixnu_user_mm_tlb_state.target_done);
		status.target_error = atomic_read(&lixnu_user_mm_tlb_state.target_error);
		status.owner_cpu = atomic_read(&lixnu_user_mm_tlb_state.owner_cpu);
		status.target_cpu = atomic_read(&lixnu_user_mm_tlb_state.target_cpu);
		status.freed_tables =
			atomic_read_acquire(&lixnu_test_tlb_progress_observed_freed_tables);
		status.irq_off_window_ns = READ_ONCE(lixnu_user_mm_tlb_state.irq_off_window_ns);
		status.irq_off_window_end_monotonic_ns =
			READ_ONCE(lixnu_user_mm_tlb_state.irq_off_window_end_monotonic_ns);
		if (copy_to_user((void __user *)argument, &status, sizeof(status)))
			return -EFAULT;
		return 0;
	case LIXNU_USER_MM_TLB_TARGET:
		return lixnu_user_mm_tlb_target((void __user *)argument);
	default:
		error = -ENOTTY;
		return error;
	}
}

static const struct file_operations lixnu_user_mm_tlb_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = lixnu_user_mm_tlb_ioctl,
	.compat_ioctl = lixnu_user_mm_tlb_ioctl,
	.llseek = noop_llseek,
};

static struct miscdevice lixnu_user_mm_tlb_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "lixnu-user-mm-tlb-progress",
	.fops = &lixnu_user_mm_tlb_fops,
	.mode = 0600,
};

static int __init lixnu_user_mm_tlb_init(void)
{
	int error;

	lixnu_user_mm_tlb_reset();
	atomic_set(&lixnu_user_mm_tlb_state.active, 0);
	error = misc_register(&lixnu_user_mm_tlb_device);
	if (error)
		return error;
	pr_info("LIXNU_TEST_USER_MM_TLB_PROGRESS_READY\n");
	return 0;
}

static void __exit lixnu_user_mm_tlb_exit(void)
{
	misc_deregister(&lixnu_user_mm_tlb_device);
	pr_info("LIXNU_TEST_USER_MM_TLB_PROGRESS_UNLOADED\n");
}

module_init(lixnu_user_mm_tlb_init);
module_exit(lixnu_user_mm_tlb_exit);
MODULE_DESCRIPTION("Disposable Linux user-mm TLB progress probe; no XNU execution");
MODULE_LICENSE("GPL");

// SPDX-License-Identifier: GPL-2.0-only
/*
 * Disposable Linux v6.12 probe for synchronous kernel-range TLB progress.
 * This code runs only in the test guest; it does not execute XNU.
 */
#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/cpu.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/irqflags.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/preempt.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/vmalloc.h>
#include <asm/apic.h>
#include <asm/apicdef.h>
#include <asm/cpufeature.h>
#include <asm/irq_vectors.h>
#include <asm/special_insns.h>
#include <asm/processor.h>

#define TLB_IRQ_OFF_WINDOW_NS 100000000ULL
#define TLB_WORKER_TIMEOUT_MS 5000
#define TLB_COMPLETION_TIMEOUT_MS 30000
#define TLB_OWNER_WAIT_TIMEOUT_MS 90000
#define TLB_TEST_PAGE_VALUE 0x5a

extern atomic_t lixnu_test_tlb_progress_armed;
extern atomic_t lixnu_test_tlb_progress_owner_pid;
extern atomic_t lixnu_test_tlb_progress_flush_entered;

struct lixnu_tlb_progress_probe {
	struct completion owner_done;
	struct completion remote_ready;
	struct completion remote_start;
	struct completion remote_irq_off_ready;
	struct completion remote_done;
	struct completion vfree_done;
	struct task_struct *owner_task;
	struct task_struct *remote_task;
	void *vmalloc_area;
	unsigned int owner_cpu;
	unsigned int remote_cpu;
	unsigned long owner_cr4;
	unsigned long remote_cr4;
	u64 irq_off_window_ns;
	u64 vfree_elapsed_ns;
	atomic_t abort;
	atomic_t remote_irq_off;
	atomic_t vfree_completed;
	atomic_t vfree_completed_during_irq_off;
	int remote_error;
	int owner_error;
	int workers_safe_to_unload;
	unsigned int call_ipi_vector;
};

static struct lixnu_tlb_progress_probe lixnu_tlb_probe;

static bool lixnu_tlb_apic_vector_pending(unsigned int vector)
{
	struct apic *local_apic = READ_ONCE(apic);
	u32 irr;

	if (!local_apic || !local_apic->read)
		return false;

	irr = local_apic->read(APIC_IRR + (vector / 32 * 0x10));
	return !!(irr & (1U << (vector % 32)));
}

static unsigned int lixnu_tlb_call_ipi_pending(void)
{
	if (lixnu_tlb_apic_vector_pending(CALL_FUNCTION_SINGLE_VECTOR))
		return CALL_FUNCTION_SINGLE_VECTOR;
	if (lixnu_tlb_apic_vector_pending(CALL_FUNCTION_VECTOR))
		return CALL_FUNCTION_VECTOR;
	return 0;
}

static int lixnu_tlb_find_other_online_cpu(unsigned int owner_cpu)
{
	int cpu;

	for_each_online_cpu(cpu) {
		if (cpu != owner_cpu)
			return cpu;
	}

	return -EOPNOTSUPP;
}

/* Keep kthread state alive until its owner invokes kthread_stop(). */
static void lixnu_tlb_wait_for_stop(void)
{
	for (;;) {
		set_current_state(TASK_INTERRUPTIBLE);
		if (kthread_should_stop())
			break;
		schedule();
	}
	__set_current_state(TASK_RUNNING);
}

static int lixnu_tlb_remote_thread(void *opaque)
{
	struct lixnu_tlb_progress_probe *probe = opaque;
	unsigned long flags;
	u64 start_ns, timeout_ns;
	int error = 0;

	probe->remote_cpu = get_cpu();
	probe->remote_cr4 = __read_cr4();
	put_cpu();
	complete(&probe->remote_ready);
	if (!wait_for_completion_timeout(&probe->remote_start,
					 msecs_to_jiffies(TLB_WORKER_TIMEOUT_MS))) {
		error = -ETIMEDOUT;
		goto out;
	}
	if (atomic_read(&probe->abort)) {
		error = -ECANCELED;
		goto out;
	}
	if (!probe->vmalloc_area ||
	    READ_ONCE(*(u8 *)probe->vmalloc_area) != TLB_TEST_PAGE_VALUE) {
		error = -EUCLEAN;
		goto out;
	}

	preempt_disable();
	local_irq_save(flags);
	atomic_set(&probe->remote_irq_off, 1);
	smp_mb__after_atomic();
	complete(&probe->remote_irq_off_ready);
	timeout_ns = ktime_get_ns() +
		     (u64)TLB_WORKER_TIMEOUT_MS * NSEC_PER_MSEC;
	while (!atomic_read_acquire(&lixnu_test_tlb_progress_flush_entered)) {
		if (atomic_read(&probe->abort)) {
			error = -ECANCELED;
			goto restore_irqs;
		}
		if (ktime_get_ns() >= timeout_ns) {
			error = -ETIMEDOUT;
			goto restore_irqs;
		}
		cpu_relax();
	}

	/* Prove the IPI reached local APIC IRR before measuring the IRQ-off window. */
	timeout_ns = ktime_get_ns() +
		     (u64)TLB_WORKER_TIMEOUT_MS * NSEC_PER_MSEC;
	while (!(probe->call_ipi_vector = lixnu_tlb_call_ipi_pending())) {
		if (atomic_read(&probe->abort)) {
			error = -ECANCELED;
			goto restore_irqs;
		}
		if (ktime_get_ns() >= timeout_ns) {
			error = -ETIMEDOUT;
			goto restore_irqs;
		}
		cpu_relax();
	}
	start_ns = ktime_get_ns();
	do {
		if (atomic_read(&probe->vfree_completed))
			atomic_set(&probe->vfree_completed_during_irq_off, 1);
		cpu_relax();
	} while (ktime_get_ns() - start_ns < TLB_IRQ_OFF_WINDOW_NS);
	if (atomic_read(&probe->vfree_completed))
		atomic_set(&probe->vfree_completed_during_irq_off, 1);
	probe->irq_off_window_ns = ktime_get_ns() - start_ns;

restore_irqs:
	local_irq_restore(flags);
	preempt_enable();
	atomic_set(&probe->remote_irq_off, 0);
	if (!error &&
	    !wait_for_completion_timeout(&probe->vfree_done,
					 msecs_to_jiffies(TLB_COMPLETION_TIMEOUT_MS)))
		error = -ETIMEDOUT;
out:
	probe->remote_error = error;
	complete(&probe->remote_done);
	lixnu_tlb_wait_for_stop();
	return error;
}

static void lixnu_tlb_abort_remote(struct lixnu_tlb_progress_probe *probe)
{
	if (!probe->remote_task)
		return;

	atomic_set(&probe->abort, 1);
	complete_all(&probe->remote_start);
	if (!wait_for_completion_timeout(&probe->remote_done,
					 msecs_to_jiffies(TLB_WORKER_TIMEOUT_MS))) {
		probe->workers_safe_to_unload = 0;
		return;
	}
	kthread_stop(probe->remote_task);
	probe->remote_task = NULL;
}

static int lixnu_tlb_owner_thread(void *opaque)
{
	struct lixnu_tlb_progress_probe *probe = opaque;
	u64 start_ns;
	int error, remote_cpu;

	probe->owner_cpu = get_cpu();
	probe->owner_cr4 = __read_cr4();
	put_cpu();
	remote_cpu = lixnu_tlb_find_other_online_cpu(probe->owner_cpu);
	if (remote_cpu < 0) {
		error = remote_cpu;
		goto out;
	}
	probe->remote_cpu = remote_cpu;

	probe->vmalloc_area = vmalloc(PAGE_SIZE);
	if (!probe->vmalloc_area) {
		error = -ENOMEM;
		goto out;
	}
	WRITE_ONCE(*(u8 *)probe->vmalloc_area, TLB_TEST_PAGE_VALUE);

	probe->remote_task = kthread_create(lixnu_tlb_remote_thread, probe,
					    "lixnu-tlb-remote");
	if (IS_ERR(probe->remote_task)) {
		error = PTR_ERR(probe->remote_task);
		probe->remote_task = NULL;
		goto free_area;
	}
	kthread_bind(probe->remote_task, remote_cpu);
	wake_up_process(probe->remote_task);
	if (!wait_for_completion_timeout(&probe->remote_ready,
					 msecs_to_jiffies(TLB_WORKER_TIMEOUT_MS))) {
		error = -ETIMEDOUT;
		goto abort_remote;
	}
	complete(&probe->remote_start);
	if (!wait_for_completion_timeout(&probe->remote_irq_off_ready,
					 msecs_to_jiffies(TLB_WORKER_TIMEOUT_MS))) {
		error = -ETIMEDOUT;
		goto abort_remote;
	}
	if (atomic_read(&probe->abort) ||
	    !atomic_read(&probe->remote_irq_off)) {
		error = -EUCLEAN;
		goto abort_remote;
	}

	atomic_set(&lixnu_test_tlb_progress_flush_entered, 0);
	atomic_set_release(&lixnu_test_tlb_progress_owner_pid, current->pid);
	atomic_set_release(&lixnu_test_tlb_progress_armed, 1);
	start_ns = ktime_get_ns();
	vfree(probe->vmalloc_area);
	atomic_set_release(&lixnu_test_tlb_progress_armed, 0);
	atomic_set_release(&lixnu_test_tlb_progress_owner_pid, -1);
	probe->vmalloc_area = NULL;
	probe->vfree_elapsed_ns = ktime_get_ns() - start_ns;
	atomic_set(&probe->vfree_completed, 1);
	smp_mb__after_atomic();
	complete(&probe->vfree_done);

	if (!wait_for_completion_timeout(&probe->remote_done,
					 msecs_to_jiffies(TLB_COMPLETION_TIMEOUT_MS))) {
		probe->workers_safe_to_unload = 0;
		error = -ETIMEDOUT;
		goto out;
	}
	if (probe->remote_error)
		error = probe->remote_error;
	else if (probe->owner_cpu == probe->remote_cpu ||
		 !probe->call_ipi_vector ||
		 probe->irq_off_window_ns < TLB_IRQ_OFF_WINDOW_NS / 2 ||
		 atomic_read(&probe->vfree_completed_during_irq_off) ||
		 probe->vfree_elapsed_ns < TLB_IRQ_OFF_WINDOW_NS / 2)
		error = -EUCLEAN;
	else
		error = 0;

	kthread_stop(probe->remote_task);
	probe->remote_task = NULL;
	goto free_area;

abort_remote:
	lixnu_tlb_abort_remote(probe);
	if (!probe->workers_safe_to_unload)
		goto out;
free_area:
	if (probe->vmalloc_area) {
		vfree(probe->vmalloc_area);
		probe->vmalloc_area = NULL;
	}
	if (!probe->workers_safe_to_unload)
		goto out;
out:
	probe->owner_error = error;
	complete(&probe->owner_done);
	lixnu_tlb_wait_for_stop();
	return error;
}

static void lixnu_tlb_log_runtime_profile(void)
{
	pr_info("LIXNU_TEST_X86_RUNTIME_PROFILE "
		"boot_bitmap_smap=%d kernel_enabled_smap=%d "
		"boot_bitmap_pti=%d kernel_enabled_pti=%d "
		"boot_bitmap_pcid=%d kernel_enabled_pcid=%d "
		"boot_bitmap_fred=%d kernel_enabled_fred=%d "
		"boot_bitmap_fence_swapgs_kernel=%d kernel_enabled_fence_swapgs_kernel=%d "
		"boot_bitmap_call_depth=%d kernel_enabled_call_depth=%d\n",
		!!boot_cpu_has(X86_FEATURE_SMAP),
		!!cpu_feature_enabled(X86_FEATURE_SMAP),
		!!boot_cpu_has(X86_FEATURE_PTI),
		!!cpu_feature_enabled(X86_FEATURE_PTI),
		!!boot_cpu_has(X86_FEATURE_PCID),
		!!cpu_feature_enabled(X86_FEATURE_PCID),
		!!boot_cpu_has(X86_FEATURE_FRED),
		!!cpu_feature_enabled(X86_FEATURE_FRED),
		!!boot_cpu_has(X86_FEATURE_FENCE_SWAPGS_KERNEL),
		!!cpu_feature_enabled(X86_FEATURE_FENCE_SWAPGS_KERNEL),
		!!boot_cpu_has(X86_FEATURE_CALL_DEPTH),
		!!cpu_feature_enabled(X86_FEATURE_CALL_DEPTH));
}

static int __init lixnu_tlb_progress_init(void)
{
	int owner_cpu, error, worker_error;

	memset(&lixnu_tlb_probe, 0, sizeof(lixnu_tlb_probe));
	init_completion(&lixnu_tlb_probe.owner_done);
	init_completion(&lixnu_tlb_probe.remote_ready);
	init_completion(&lixnu_tlb_probe.remote_start);
	init_completion(&lixnu_tlb_probe.remote_irq_off_ready);
	init_completion(&lixnu_tlb_probe.remote_done);
	init_completion(&lixnu_tlb_probe.vfree_done);
	atomic_set(&lixnu_tlb_probe.abort, 0);
	atomic_set(&lixnu_tlb_probe.remote_irq_off, 0);
	atomic_set(&lixnu_tlb_probe.vfree_completed, 0);
	atomic_set(&lixnu_tlb_probe.vfree_completed_during_irq_off, 0);
	atomic_set_release(&lixnu_test_tlb_progress_armed, 0);
	atomic_set_release(&lixnu_test_tlb_progress_owner_pid, -1);
	atomic_set(&lixnu_test_tlb_progress_flush_entered, 0);
	lixnu_tlb_probe.workers_safe_to_unload = 1;
	lixnu_tlb_log_runtime_profile();

	owner_cpu = cpumask_first(cpu_online_mask);
	if (lixnu_tlb_find_other_online_cpu(owner_cpu) < 0)
		return -EOPNOTSUPP;
	lixnu_tlb_probe.owner_task = kthread_create(lixnu_tlb_owner_thread,
						   &lixnu_tlb_probe,
						   "lixnu-tlb-owner");
	if (IS_ERR(lixnu_tlb_probe.owner_task))
		return PTR_ERR(lixnu_tlb_probe.owner_task);
	kthread_bind(lixnu_tlb_probe.owner_task, owner_cpu);
	wake_up_process(lixnu_tlb_probe.owner_task);
	if (!wait_for_completion_timeout(&lixnu_tlb_probe.owner_done,
					 msecs_to_jiffies(TLB_OWNER_WAIT_TIMEOUT_MS))) {
		__module_get(THIS_MODULE);
		pr_emerg("lixnu-tlb-progress: owner timed out; pinning test module\n");
		return 0;
	}

	error = lixnu_tlb_probe.owner_error;
	worker_error = kthread_stop(lixnu_tlb_probe.owner_task);
	lixnu_tlb_probe.owner_task = NULL;
	if (!lixnu_tlb_probe.workers_safe_to_unload) {
		__module_get(THIS_MODULE);
		pr_emerg("lixnu-tlb-progress: worker may still run; pinning test module\n");
		return 0;
	}
	if (!error)
		error = worker_error;
	if (error)
		return error;

	pr_info("LIXNU_TEST_X86_RUNTIME_PROFILE_CPU role=owner cpu=%u cr4_smap=%d cr4_pcide=%d\n",
		lixnu_tlb_probe.owner_cpu,
		!!(lixnu_tlb_probe.owner_cr4 & X86_CR4_SMAP),
		!!(lixnu_tlb_probe.owner_cr4 & X86_CR4_PCIDE));
	pr_info("LIXNU_TEST_X86_RUNTIME_PROFILE_CPU role=remote cpu=%u cr4_smap=%d cr4_pcide=%d\n",
		lixnu_tlb_probe.remote_cpu,
		!!(lixnu_tlb_probe.remote_cr4 & X86_CR4_SMAP),
		!!(lixnu_tlb_probe.remote_cr4 & X86_CR4_PCIDE));
	pr_info("LIXNU_TEST_TLB_PROGRESS_PASS owner_cpu=%u remote_cpu=%u call_ipi_vector=%#x irq_off_window_ns=%llu vfree_ns=%llu completed_during=0 completed_after=1\n",
		lixnu_tlb_probe.owner_cpu, lixnu_tlb_probe.remote_cpu,
		lixnu_tlb_probe.call_ipi_vector,
		(unsigned long long)lixnu_tlb_probe.irq_off_window_ns,
		(unsigned long long)lixnu_tlb_probe.vfree_elapsed_ns);
	return 0;
}

static void __exit lixnu_tlb_progress_exit(void)
{
	pr_info("LIXNU_TEST_TLB_PROGRESS_UNLOADED\n");
}

module_init(lixnu_tlb_progress_init);
module_exit(lixnu_tlb_progress_exit);
MODULE_DESCRIPTION("Disposable Linux TLB progress probe; does not execute XNU");
MODULE_LICENSE("GPL");

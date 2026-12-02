// SPDX-License-Identifier: GPL-2.0-only
/*
 * Disposable Linux 6.12 probe for a remote-call IPI while the
 * target CPU is not servicing local Linux interrupts.
 */
#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/cpu.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/irqflags.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/preempt.h>
#include <linux/sched.h>
#include <linux/smp.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/vmalloc.h>
#include <asm/processor.h>

#include <linux/lixnu_test_mediation.h>

#define IPI_IRQ_OFF_WINDOW_NS 100000000ULL
#define TLB_START_TIMEOUT_NS 1000000000ULL
#define TLB_TEST_PATTERN 0x6c69784e55544c42ULL
#define IPI_WORKER_TIMEOUT_MS 5000
#define OWNER_WAIT_TIMEOUT_MS 20000

struct lixnu_ipi_progress_probe {
	struct completion owner_done;
	struct completion remote_ready;
	struct completion remote_start;
	struct completion remote_done;
	struct completion callback_done;
	struct completion tlb_ready;
	struct completion tlb_start;
	struct completion tlb_done;
	struct task_struct *owner_task;
	struct task_struct *remote_task;
	struct task_struct *tlb_task;
	struct lixnu_test_mediation_owner_token owner;
	unsigned int owner_cpu;
	unsigned int remote_cpu;
	u64 irq_off_window_ns;
	u64 tlb_irq_off_window_ns;
	void *tlb_mapping;
	atomic_t ipi_queued;
	atomic_t callback_seen;
	atomic_t callback_cpu;
	atomic_t remote_completed;
	atomic_t tlb_flush_started;
	atomic_t tlb_flush_completed;
	int remote_error;
	int tlb_error;
	int owner_error;
	int workers_safe_to_unload;
	int ipi_queued_during_window;
	int callback_during_window;
	int remote_completed_during_window;
	int tlb_flush_started_during_window;
	int tlb_flush_completed_during_window;
};

static struct lixnu_ipi_progress_probe lixnu_ipi_probe;

static int lixnu_find_other_online_cpu(unsigned int owner_cpu)
{
	int cpu;

	for_each_online_cpu(cpu) {
		if (cpu != owner_cpu)
			return cpu;
	}

	return -EOPNOTSUPP;
}

/* Keep the kthread state alive until its owner calls kthread_stop(). */
static void lixnu_ipi_wait_for_stop(void)
{
	for (;;) {
		set_current_state(TASK_INTERRUPTIBLE);
		if (kthread_should_stop())
			break;
		schedule();
	}
	__set_current_state(TASK_RUNNING);
}

static void lixnu_ipi_progress_callback(void *opaque)
{
	struct lixnu_ipi_progress_probe *probe = opaque;

	atomic_set(&probe->callback_cpu, raw_smp_processor_id());
	smp_wmb();
	atomic_set(&probe->callback_seen, 1);
	complete(&probe->callback_done);
}

static int lixnu_ipi_remote_thread(void *opaque)
{
	struct lixnu_ipi_progress_probe *probe = opaque;

	complete(&probe->remote_ready);
	if (!wait_for_completion_timeout(&probe->remote_start,
					 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		probe->remote_error = -ETIMEDOUT;
		complete(&probe->remote_done);
		lixnu_ipi_wait_for_stop();
		return probe->remote_error;
	}
	if (kthread_should_stop()) {
		probe->remote_error = -ECANCELED;
		complete(&probe->remote_done);
		lixnu_ipi_wait_for_stop();
		return probe->remote_error;
	}

	probe->remote_error = smp_call_function_single(probe->owner_cpu,
					lixnu_ipi_progress_callback, probe, 0);
	if (probe->remote_error) {
		complete(&probe->remote_done);
		lixnu_ipi_wait_for_stop();
		return probe->remote_error;
	}
	atomic_set(&probe->ipi_queued, 1);
	smp_mb__after_atomic();
	if (!wait_for_completion_timeout(&probe->callback_done,
					 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		probe->remote_error = -ETIMEDOUT;
		probe->workers_safe_to_unload = 0;
	}
	atomic_set(&probe->remote_completed, 1);
	complete(&probe->remote_done);
	lixnu_ipi_wait_for_stop();
	return probe->remote_error;
}

static int lixnu_ipi_tlb_remote_thread(void *opaque)
{
	struct lixnu_ipi_progress_probe *probe = opaque;
	unsigned long start, end;
	int error = 0;

	if (!probe->tlb_mapping ||
	    READ_ONCE(*(u64 *)probe->tlb_mapping) != TLB_TEST_PATTERN)
		error = -EUCLEAN;
	probe->tlb_error = error;
	complete(&probe->tlb_ready);
	if (error)
		goto out;
	if (!wait_for_completion_timeout(&probe->tlb_start,
					 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		error = -ETIMEDOUT;
		goto out;
	}
	if (kthread_should_stop()) {
		error = -ECANCELED;
		goto out;
	}

	atomic_set(&probe->tlb_flush_started, 1);
	smp_mb__after_atomic();
	start = (unsigned long)probe->tlb_mapping;
	end = start + PAGE_SIZE;
	error = lixnu_test_mediation_flush_kernel_range(&probe->owner, start, end);
	probe->tlb_error = error;
	if (!error) {
		atomic_set(&probe->tlb_flush_completed, 1);
		smp_mb__after_atomic();
	}

out:
	probe->tlb_error = error;
	complete(&probe->tlb_done);
	lixnu_ipi_wait_for_stop();
	return error;
}

static int lixnu_ipi_run_tlb_probe(struct lixnu_ipi_progress_probe *probe)
{
	unsigned long flags;
	u64 start_ns;
	int error = 0, worker_error;

	atomic_set(&probe->tlb_flush_started, 0);
	atomic_set(&probe->tlb_flush_completed, 0);
	probe->tlb_irq_off_window_ns = 0;
	probe->tlb_flush_started_during_window = 0;
	probe->tlb_flush_completed_during_window = 0;
	probe->tlb_error = 0;
	probe->tlb_mapping = vmalloc(PAGE_SIZE);
	if (!probe->tlb_mapping) {
		error = -ENOMEM;
		goto free_mapping;
	}
	WRITE_ONCE(*(u64 *)probe->tlb_mapping, TLB_TEST_PATTERN);
	if (READ_ONCE(*(u64 *)probe->tlb_mapping) != TLB_TEST_PATTERN) {
		error = -EUCLEAN;
		goto free_mapping;
	}

	init_completion(&probe->tlb_ready);
	init_completion(&probe->tlb_start);
	init_completion(&probe->tlb_done);
	probe->tlb_task = kthread_create(lixnu_ipi_tlb_remote_thread, probe,
					 "lixnu-tlb-remote");
	if (IS_ERR(probe->tlb_task)) {
		error = PTR_ERR(probe->tlb_task);
		probe->tlb_task = NULL;
		goto free_mapping;
	}
	kthread_bind(probe->tlb_task, probe->remote_cpu);
	wake_up_process(probe->tlb_task);
	if (!wait_for_completion_timeout(&probe->tlb_ready,
					 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		error = -ETIMEDOUT;
		goto stop_tlb_worker;
	}
	if (probe->tlb_error) {
		error = probe->tlb_error;
		goto stop_tlb_worker;
	}

	preempt_disable();
	local_irq_save(flags);
	start_ns = ktime_get_ns();
	complete(&probe->tlb_start);
	while (!atomic_read(&probe->tlb_flush_started) &&
	       ktime_get_ns() - start_ns < TLB_START_TIMEOUT_NS)
		cpu_relax();
	if (atomic_read(&probe->tlb_flush_started)) {
		start_ns = ktime_get_ns();
		while (ktime_get_ns() - start_ns < IPI_IRQ_OFF_WINDOW_NS)
			cpu_relax();
		probe->tlb_irq_off_window_ns = ktime_get_ns() - start_ns;
		probe->tlb_flush_started_during_window =
			atomic_read(&probe->tlb_flush_started);
		probe->tlb_flush_completed_during_window =
			atomic_read(&probe->tlb_flush_completed);
	} else {
		error = -ETIMEDOUT;
	}
	local_irq_restore(flags);
	preempt_enable();

	if (!error && (!probe->tlb_flush_started_during_window ||
		       probe->tlb_flush_completed_during_window))
		error = -EUCLEAN;
	if (!wait_for_completion_timeout(&probe->tlb_done,
					 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		probe->workers_safe_to_unload = 0;
		if (!error)
			error = -ETIMEDOUT;
		pr_emerg("lixnu-ipi-progress: TLB worker did not finish; retaining its mapping and test module\n");
		return error;
	}
	if (!error && probe->tlb_error)
		error = probe->tlb_error;
	if (!error && !atomic_read(&probe->tlb_flush_completed))
		error = -EUCLEAN;

	worker_error = kthread_stop(probe->tlb_task);
	probe->tlb_task = NULL;
	if (!error && worker_error)
		error = worker_error;
	goto free_mapping;

stop_tlb_worker:
	complete_all(&probe->tlb_start);
	if (!wait_for_completion_timeout(&probe->tlb_done,
					 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		probe->workers_safe_to_unload = 0;
		return error;
	}
	worker_error = kthread_stop(probe->tlb_task);
	probe->tlb_task = NULL;
	if (!error && worker_error)
		error = worker_error;

free_mapping:
	if (probe->tlb_mapping) {
		vfree(probe->tlb_mapping);
		probe->tlb_mapping = NULL;
	}
	if (error)
		pr_err("lixnu-ipi-progress: TLB range probe failed error=%d started=%d completed_during=%d completed_after=%d window_ns=%llu\n",
		       error, probe->tlb_flush_started_during_window,
		       probe->tlb_flush_completed_during_window,
		       atomic_read(&probe->tlb_flush_completed),
		       (unsigned long long)probe->tlb_irq_off_window_ns);
	return error;
}

static int lixnu_ipi_clear_owner(struct lixnu_ipi_progress_probe *probe)
{
	int error, revoke_error;

	error = lixnu_test_mediation_release_current(&probe->owner);
	if (!error || error == -ESTALE)
		return 0;

	revoke_error = lixnu_test_mediation_revoke_owner(&probe->owner);
	if (!revoke_error || revoke_error == -ESTALE) {
		pr_err("lixnu-ipi-progress: release failed (%d); revoke cleared owner\n",
		       error);
		return error;
	}

	pr_emerg("lixnu-ipi-progress: release (%d) and revoke (%d) failed\n",
		 error, revoke_error);
	probe->workers_safe_to_unload = 0;
	return revoke_error;
}

static int lixnu_ipi_owner_thread(void *opaque)
{
	struct lixnu_ipi_progress_probe *probe = opaque;
	unsigned long flags;
	u64 start_ns;
	int owner_cpu, remote_cpu, error, cleanup_error;

	owner_cpu = get_cpu();
	error = lixnu_test_mediation_claim_current(&probe->owner);
	put_cpu();
	if (error)
		goto out;
	if (probe->owner.cpu != owner_cpu) {
		error = -EXDEV;
		goto release_owner;
	}
	probe->owner_cpu = probe->owner.cpu;

	remote_cpu = lixnu_find_other_online_cpu(probe->owner_cpu);
	if (remote_cpu < 0) {
		error = remote_cpu;
		goto release_owner;
	}
	probe->remote_cpu = remote_cpu;

	probe->remote_task = kthread_create(lixnu_ipi_remote_thread, probe,
					    "lixnu-ipi-remote");
	if (IS_ERR(probe->remote_task)) {
		error = PTR_ERR(probe->remote_task);
		probe->remote_task = NULL;
		goto release_owner;
	}
	kthread_bind(probe->remote_task, remote_cpu);
	wake_up_process(probe->remote_task);
	if (!wait_for_completion_timeout(&probe->remote_ready,
					 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		error = -ETIMEDOUT;
		goto stop_remote;
	}

	/*
	 * Signal the other vCPU only after local IRQs are masked. It queues a
	 * call-function IPI and waits for its callback; the bounded window proves
	 * the callback cannot run until this CPU restores Linux interrupt service.
	 * This is a negative test-only observation, not an XNU path.
	 */
	preempt_disable();
	local_irq_save(flags);
	start_ns = ktime_get_ns();
	complete(&probe->remote_start);
	while (ktime_get_ns() - start_ns < IPI_IRQ_OFF_WINDOW_NS)
		cpu_relax();
	probe->irq_off_window_ns = ktime_get_ns() - start_ns;
	probe->ipi_queued_during_window =
		atomic_read(&probe->ipi_queued);
	probe->callback_during_window = atomic_read(&probe->callback_seen);
	probe->remote_completed_during_window =
		atomic_read(&probe->remote_completed);
	local_irq_restore(flags);
	preempt_enable();

	if (!probe->ipi_queued_during_window)
		error = -ETIMEDOUT;
	else if (probe->callback_during_window ||
		 probe->remote_completed_during_window)
		error = -EUCLEAN;

	if (!wait_for_completion_timeout(&probe->remote_done,
					 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		probe->workers_safe_to_unload = 0;
		if (!error)
			error = -ETIMEDOUT;
		goto release_owner;
	}
	if (!error && probe->remote_error)
		error = probe->remote_error;
	if (!error && (!atomic_read(&probe->callback_seen) ||
		       !atomic_read(&probe->remote_completed) ||
		       atomic_read(&probe->callback_cpu) != probe->owner_cpu))
		error = -EUCLEAN;

	kthread_stop(probe->remote_task);
	probe->remote_task = NULL;
	if (!error)
		error = lixnu_ipi_run_tlb_probe(probe);
	goto release_owner;

stop_remote:
	complete_all(&probe->remote_start);
	if (wait_for_completion_timeout(&probe->remote_done,
				       msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		kthread_stop(probe->remote_task);
		probe->remote_task = NULL;
	} else {
		probe->workers_safe_to_unload = 0;
	}

release_owner:
	if (probe->tlb_task) {
		complete_all(&probe->tlb_start);
		if (wait_for_completion_timeout(&probe->tlb_done,
						msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
			kthread_stop(probe->tlb_task);
			probe->tlb_task = NULL;
			if (probe->tlb_mapping) {
				vfree(probe->tlb_mapping);
				probe->tlb_mapping = NULL;
			}
		} else {
			probe->workers_safe_to_unload = 0;
			pr_emerg("lixnu-ipi-progress: TLB worker may still run during cleanup\n");
		}
	}
	cleanup_error = lixnu_ipi_clear_owner(probe);
	if (!error && cleanup_error)
		error = cleanup_error;
	if (probe->remote_task) {
		complete_all(&probe->remote_start);
		if (wait_for_completion_timeout(&probe->remote_done,
						msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
			kthread_stop(probe->remote_task);
			probe->remote_task = NULL;
		} else {
			probe->workers_safe_to_unload = 0;
		}
	}
out:
	probe->owner_error = error;
	complete(&probe->owner_done);
	lixnu_ipi_wait_for_stop();
	return error;
}

static int __init lixnu_ipi_progress_init(void)
{
	int owner_cpu, error, worker_error;

	memset(&lixnu_ipi_probe, 0, sizeof(lixnu_ipi_probe));
	init_completion(&lixnu_ipi_probe.owner_done);
	init_completion(&lixnu_ipi_probe.remote_ready);
	init_completion(&lixnu_ipi_probe.remote_start);
	init_completion(&lixnu_ipi_probe.remote_done);
	init_completion(&lixnu_ipi_probe.callback_done);
	atomic_set(&lixnu_ipi_probe.ipi_queued, 0);
	atomic_set(&lixnu_ipi_probe.callback_seen, 0);
	atomic_set(&lixnu_ipi_probe.callback_cpu, -1);
	atomic_set(&lixnu_ipi_probe.remote_completed, 0);
	lixnu_ipi_probe.owner.version = LIXNU_TEST_MEDIATION_OWNER_VERSION;
	lixnu_ipi_probe.owner.cpu = LIXNU_TEST_MEDIATION_OWNER_ANY_CPU;
	lixnu_ipi_probe.workers_safe_to_unload = 1;

	owner_cpu = cpumask_first(cpu_online_mask);
	if (lixnu_find_other_online_cpu(owner_cpu) < 0)
		return -EOPNOTSUPP;
	lixnu_ipi_probe.owner_task = kthread_create(lixnu_ipi_owner_thread,
						    &lixnu_ipi_probe,
						    "lixnu-ipi-owner");
	if (IS_ERR(lixnu_ipi_probe.owner_task))
		return PTR_ERR(lixnu_ipi_probe.owner_task);
	kthread_bind(lixnu_ipi_probe.owner_task, owner_cpu);
	wake_up_process(lixnu_ipi_probe.owner_task);
	if (!wait_for_completion_timeout(&lixnu_ipi_probe.owner_done,
					 msecs_to_jiffies(OWNER_WAIT_TIMEOUT_MS))) {
		__module_get(THIS_MODULE);
		pr_emerg("lixnu-ipi-progress: owner timed out; pinning test module\n");
		return 0;
	}

	error = lixnu_ipi_probe.owner_error;
	worker_error = kthread_stop(lixnu_ipi_probe.owner_task);
	lixnu_ipi_probe.owner_task = NULL;
	if (!lixnu_ipi_probe.workers_safe_to_unload) {
		__module_get(THIS_MODULE);
		pr_emerg("lixnu-ipi-progress: worker may still run; pinning test module\n");
		return 0;
	}
	if (!error)
		error = worker_error;
	if (error)
		return error;

	pr_info("LIXNU_TEST_MEDIATION_TLB_PROGRESS_PASS owner_cpu=%u remote_cpu=%u window_ns=%llu flush_started=1 completed_during=0 completed_after=1\n",
		lixnu_ipi_probe.owner_cpu, lixnu_ipi_probe.remote_cpu,
		(unsigned long long)lixnu_ipi_probe.tlb_irq_off_window_ns);
	pr_info("LIXNU_TEST_MEDIATION_IPI_PROGRESS_PASS owner_cpu=%u remote_cpu=%u window_ns=%llu ipi_queued=1 callback_during=0 completed_during=0 callback_after=1 completed_after=1\n",
		lixnu_ipi_probe.owner_cpu, lixnu_ipi_probe.remote_cpu,
		(unsigned long long)lixnu_ipi_probe.irq_off_window_ns);
	return 0;
}

static void __exit lixnu_ipi_progress_exit(void)
{
	pr_info("LIXNU_TEST_MEDIATION_IPI_PROGRESS_UNLOADED\n");
}

module_init(lixnu_ipi_progress_init);
module_exit(lixnu_ipi_progress_exit);
MODULE_DESCRIPTION("Disposable Linux IPI/TLB progress probe; does not execute XNU");
MODULE_LICENSE("GPL");

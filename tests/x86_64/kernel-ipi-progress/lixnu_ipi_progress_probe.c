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
#include <linux/interrupt.h>
#include <linux/irqflags.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/percpu.h>
#include <linux/preempt.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/smp.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/types.h>
#include <asm/current.h>
#include <asm/cpufeature.h>
#include <asm/irq_vectors.h>
#include <asm/processor.h>

#include <linux/lixnu_test_mediation.h>
#include <linux/lixnu_test_ipi_wrapper_audit.h>

#define IPI_IRQ_OFF_WINDOW_NS 100000000ULL
#define IPI_WORKER_TIMEOUT_MS 5000
#define OWNER_WAIT_TIMEOUT_MS 20000

struct lixnu_ipi_context_snapshot {
	unsigned int cpu;
	unsigned int task_pid;
	unsigned int preempt_count;
	unsigned int softirq_pending;
	unsigned long stack_pointer;
	bool irqs_disabled;
	bool in_hardirq;
	bool in_serving_softirq;
	bool in_task;
	bool rcu_watching;
	bool hardirq_stack_inuse;
};

struct lixnu_ipi_progress_probe {
	struct completion owner_done;
	struct completion remote_ready;
	struct completion remote_start;
	struct completion remote_done;
	struct completion callback_done;
	struct completion many_start;
	struct task_struct *owner_task;
	struct task_struct *remote_task;
	struct lixnu_test_mediation_owner_token owner;
	unsigned int owner_cpu;
	unsigned int owner_pid;
	unsigned int remote_cpu;
	unsigned int observer_cpu;
	u64 irq_off_window_ns;
	atomic_t ipi_queued;
	atomic_t callback_seen;
	atomic_t callback_cpu;
	atomic_t remote_completed;
	atomic_t many_callback_owner;
	atomic_t many_callback_observer;
	atomic_t wrapper_tag_errors;
	int remote_error;
	int owner_error;
	int workers_safe_to_unload;
	int ipi_queued_during_window;
	int callback_during_window;
	int remote_completed_during_window;
	bool callback_snapshots_valid;
	bool owner_snapshots_valid;
	bool wrapper_audit_valid;
	bool call_depth_samples_valid;
	bool call_depth_tracking_configured;
	bool call_depth_feature_present;
	bool call_depth_runtime_feature;
	bool call_depth_tracking_active;
	bool call_depth_worker_before_restore_irqs_disabled;
	bool call_depth_worker_resumed_irqs_disabled;
	u64 call_depth_worker_before_restore;
	u64 call_depth_worker_resumed;
	unsigned int call_depth_worker_before_restore_cpu;
	unsigned int call_depth_worker_resumed_cpu;
	unsigned int call_depth_worker_before_restore_preempt_count;
	unsigned int call_depth_worker_resumed_preempt_count;
	struct lixnu_test_ipi_wrapper_report owner_wrapper_report;
	struct lixnu_test_ipi_wrapper_report observer_wrapper_report;
	struct lixnu_ipi_context_snapshot owner_before;
	struct lixnu_ipi_context_snapshot owner_irq_off;
	struct lixnu_ipi_context_snapshot owner_after;
	struct lixnu_ipi_context_snapshot callback_entry;
	struct lixnu_ipi_context_snapshot callback_exit;
};

static struct lixnu_ipi_progress_probe lixnu_ipi_probe;

static __always_inline void
lixnu_ipi_capture_context(struct lixnu_ipi_context_snapshot *snapshot)
{
	snapshot->cpu = raw_smp_processor_id();
	snapshot->task_pid = current->pid;
	snapshot->preempt_count = preempt_count();
	snapshot->irqs_disabled = irqs_disabled();
	snapshot->in_hardirq = !!in_hardirq();
	snapshot->in_serving_softirq = !!in_serving_softirq();
	snapshot->in_task = !!in_task();
	snapshot->softirq_pending = local_softirq_pending();
	snapshot->rcu_watching = rcu_is_watching();
	snapshot->hardirq_stack_inuse =
		__this_cpu_read(pcpu_hot.hardirq_stack_inuse);
	snapshot->stack_pointer = current_stack_pointer;
}

/* Capture task state coherently while reporting the state before our guards. */
static void
lixnu_ipi_capture_task_context(struct lixnu_ipi_context_snapshot *snapshot)
{
	unsigned int task_preempt_count = preempt_count();
	bool task_irqs_disabled = irqs_disabled();
	unsigned long flags;

	preempt_disable();
	local_irq_save(flags);
	lixnu_ipi_capture_context(snapshot);
	snapshot->preempt_count = task_preempt_count;
	snapshot->irqs_disabled = task_irqs_disabled;
	local_irq_restore(flags);
	preempt_enable();
}

static void
lixnu_ipi_log_context(const char *phase,
		      const struct lixnu_ipi_context_snapshot *snapshot)
{
	pr_info("LIXNU_TEST_MEDIATION_IPI_SNAPSHOT phase=%s cpu=%u task_pid=%u preempt_count=%u irqs_disabled=%u hardirq=%u serving_softirq=%u in_task=%u softirq_pending=%#x rcu_watching=%u hardirq_stack_inuse=%u stack_pointer=%#lx\n",
		phase, snapshot->cpu, snapshot->task_pid, snapshot->preempt_count,
		(unsigned int)snapshot->irqs_disabled,
		(unsigned int)snapshot->in_hardirq,
		(unsigned int)snapshot->in_serving_softirq,
		(unsigned int)snapshot->in_task, snapshot->softirq_pending,
		(unsigned int)snapshot->rcu_watching,
		(unsigned int)snapshot->hardirq_stack_inuse,
		snapshot->stack_pointer);
}

static void lixnu_ipi_log_wrapper_report(
	const struct lixnu_test_ipi_wrapper_report *report)
{
	unsigned int event_index;

	pr_info("LIXNU_TEST_MEDIATION_IPI_WRAPPER_REPORT cpu=%u count=%u overflow=%u\n",
		report->cpu, report->count, report->overflow);
	for (event_index = 0; event_index < report->count; event_index++) {
		const struct lixnu_test_ipi_wrapper_event *event =
			&report->events[event_index];
		const struct lixnu_test_ipi_wrapper_snapshot *snapshots[] = {
			&event->entry, &event->exit,
		};
		unsigned int phase;

		for (phase = 0; phase < ARRAY_SIZE(snapshots); phase++) {
			const struct lixnu_test_ipi_wrapper_snapshot *snapshot =
				snapshots[phase];

			pr_info("LIXNU_TEST_MEDIATION_IPI_WRAPPER phase=%s event=%u cpu=%u vector=%u tag=%u task_pid=%u preempt_count=%u softirq_pending=%#x rcu_preempt_depth=%d lockdep_hardirq_context=%d lockdep_softirq_context=%d lockdep_hardirqs_enabled=%u lockdep_softirqs_enabled=%u stack_pointer=%#llx irqs_disabled=%u hardirq=%u serving_softirq=%u in_task=%u in_nmi=%u rcu_watching=%u hardirq_stack_inuse=%u lockdep_configured=%u call_depth=%#llx call_depth_tracking_configured=%u call_depth_feature_present=%u call_depth_runtime_feature=%u call_depth_tracking_active=%u call_depth_return_thunk_selected=%u complete=%u\n",
				phase ? "exit" : "entry", event_index,
				snapshot->cpu, snapshot->vector, event->tag,
				snapshot->task_pid, snapshot->preempt_count,
				snapshot->softirq_pending,
				snapshot->rcu_preempt_depth,
				snapshot->lockdep_hardirq_context,
				snapshot->lockdep_softirq_context,
				snapshot->lockdep_hardirqs_enabled,
				snapshot->lockdep_softirqs_enabled,
				(unsigned long long)snapshot->stack_pointer,
				snapshot->irqs_disabled, snapshot->in_hardirq,
				snapshot->in_serving_softirq, snapshot->in_task,
				snapshot->in_nmi, snapshot->rcu_watching,
				snapshot->hardirq_stack_inuse,
				snapshot->lockdep_configured,
				(unsigned long long)snapshot->call_depth,
				snapshot->call_depth_tracking_configured,
				snapshot->call_depth_feature_present,
				snapshot->call_depth_runtime_feature,
				snapshot->call_depth_tracking_active,
				snapshot->call_depth_return_thunk_selected,
				event->complete);
		}
	}
}

static void lixnu_ipi_log_call_depth_sample(
	const char *phase, struct lixnu_ipi_progress_probe *probe,
	unsigned int cpu, u64 value,
	unsigned int preempt_count, bool irqs_disabled)
{
	pr_info("LIXNU_TEST_MEDIATION_IPI_CALL_DEPTH phase=%s cpu=%u preempt_count=%u irqs_disabled=%u tracking_configured=%u feature_present=%u runtime_feature=%u tracking_active=%u value=%#llx\n",
		phase, cpu,
		preempt_count, (unsigned int)irqs_disabled,
		(unsigned int)probe->call_depth_tracking_configured,
		(unsigned int)probe->call_depth_feature_present,
		(unsigned int)probe->call_depth_runtime_feature,
		(unsigned int)probe->call_depth_tracking_active,
		(unsigned long long)value);
}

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
	int tag_error;

	tag_error = lixnu_test_ipi_wrapper_audit_tag_current(
		CALL_FUNCTION_SINGLE_VECTOR,
		LIXNU_TEST_IPI_WRAPPER_TAG_SINGLE_CALLBACK);
	if (tag_error)
		atomic_inc(&probe->wrapper_tag_errors);

	lixnu_ipi_capture_context(&probe->callback_entry);
	atomic_set(&probe->callback_cpu, raw_smp_processor_id());
	smp_wmb();
	atomic_set(&probe->callback_seen, 1);
	lixnu_ipi_capture_context(&probe->callback_exit);
	WRITE_ONCE(probe->callback_snapshots_valid, true);
	smp_wmb();
	complete(&probe->callback_done);
}

static void lixnu_ipi_many_callback(void *opaque)
{
	struct lixnu_ipi_progress_probe *probe = opaque;
	unsigned int cpu = raw_smp_processor_id();
	int tag_error;

	tag_error = lixnu_test_ipi_wrapper_audit_tag_current(
		CALL_FUNCTION_VECTOR,
		LIXNU_TEST_IPI_WRAPPER_TAG_MANY_CALLBACK);
	if (tag_error)
		atomic_inc(&probe->wrapper_tag_errors);

	if (cpu == probe->owner_cpu)
		atomic_inc(&probe->many_callback_owner);
	else if (cpu == probe->observer_cpu)
		atomic_inc(&probe->many_callback_observer);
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
	if (!probe->remote_error) {
		/* Owner opens the gate only after the single wrapper returns. */
		if (!wait_for_completion_timeout(&probe->many_start,
						 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS)))
			probe->remote_error = -ETIMEDOUT;
	}
	if (!probe->remote_error) {
		/* Linux v6.12's many-target helper returns void. */
		smp_call_function(lixnu_ipi_many_callback, probe, 1);
		if (atomic_read(&probe->many_callback_owner) != 1 ||
		    atomic_read(&probe->many_callback_observer) != 1)
			probe->remote_error = -EUCLEAN;
	}
	if (probe->remote_error) {
		complete(&probe->remote_done);
		lixnu_ipi_wait_for_stop();
		return probe->remote_error;
	}
	atomic_set(&probe->remote_completed, 1);
	complete(&probe->remote_done);
	lixnu_ipi_wait_for_stop();
	return probe->remote_error;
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
	u64 start_ns, callback_deadline_ns;
	int owner_cpu, remote_cpu, observer_cpu, error, cleanup_error;
	bool many_start_sent = false;

	probe->owner_pid = current->pid;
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
	observer_cpu = -1;
	{
		int cpu;

		for_each_online_cpu(cpu) {
			if (cpu != probe->owner_cpu && cpu != probe->remote_cpu) {
				observer_cpu = cpu;
				break;
			}
		}
	}
	if (observer_cpu < 0) {
		error = -EOPNOTSUPP;
		goto release_owner;
	}
	probe->observer_cpu = observer_cpu;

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
	error = lixnu_test_ipi_wrapper_audit_arm_cpu(probe->owner_cpu);
	if (error)
		goto stop_remote;
	error = lixnu_test_ipi_wrapper_audit_arm_cpu(probe->observer_cpu);
	if (error) {
		lixnu_test_ipi_wrapper_audit_stop_cpu(
			probe->owner_cpu, &probe->owner_wrapper_report);
		goto stop_remote;
	}

	/*
	 * Signal the other vCPU only after local IRQs are masked. It queues a
	 * call-function IPI and waits for its callback; the bounded window proves
	 * the callback cannot run until this CPU restores Linux interrupt service.
	 * This is a negative test-only observation, not an XNU path.
	 */
	lixnu_ipi_capture_task_context(&probe->owner_before);
	preempt_disable();
	local_irq_save(flags);
	lixnu_ipi_capture_context(&probe->owner_irq_off);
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
	probe->call_depth_tracking_configured =
		IS_ENABLED(CONFIG_MITIGATION_CALL_DEPTH_TRACKING);
	probe->call_depth_feature_present = boot_cpu_has(X86_FEATURE_CALL_DEPTH);
	probe->call_depth_runtime_feature = cpu_feature_enabled(X86_FEATURE_CALL_DEPTH);
	probe->call_depth_tracking_active =
		probe->call_depth_tracking_configured &&
		probe->call_depth_runtime_feature;
	probe->call_depth_worker_before_restore_cpu = raw_smp_processor_id();
	probe->call_depth_worker_before_restore_preempt_count = preempt_count();
	probe->call_depth_worker_before_restore_irqs_disabled = irqs_disabled();
#if IS_ENABLED(CONFIG_MITIGATION_CALL_DEPTH_TRACKING)
	probe->call_depth_worker_before_restore = __this_cpu_read(pcpu_hot.call_depth);
#else
	probe->call_depth_worker_before_restore = 0;
#endif
	local_irq_restore(flags);
#if IS_ENABLED(CONFIG_MITIGATION_CALL_DEPTH_TRACKING)
	probe->call_depth_worker_resumed = __this_cpu_read(pcpu_hot.call_depth);
#else
	probe->call_depth_worker_resumed = 0;
#endif
	probe->call_depth_worker_resumed_cpu = raw_smp_processor_id();
	probe->call_depth_worker_resumed_preempt_count = preempt_count();
	probe->call_depth_worker_resumed_irqs_disabled = irqs_disabled();
	probe->call_depth_samples_valid = true;
	/*
	 * The remote worker waits for this task-context handoff before it queues
	 * the generic call-function IPI. Keep the owner active so its wrapper
	 * boundary can be measured against this task context.
	 */
	callback_deadline_ns = ktime_get_ns() +
		(u64)IPI_WORKER_TIMEOUT_MS * NSEC_PER_MSEC;
	while (!atomic_read(&probe->remote_completed) &&
	       ktime_get_ns() < callback_deadline_ns) {
		if (!many_start_sent && atomic_read(&probe->callback_seen) &&
		    in_task() && !in_serving_softirq()) {
			complete(&probe->many_start);
			many_start_sent = true;
		}
		cpu_relax();
	}
	preempt_enable();

	if (!probe->ipi_queued_during_window)
		error = -ETIMEDOUT;
	else if (probe->callback_during_window ||
		 probe->remote_completed_during_window)
		error = -EUCLEAN;
	else if (!many_start_sent)
		error = -ETIMEDOUT;
	else if (!atomic_read(&probe->remote_completed))
		error = -ETIMEDOUT;

	if (!wait_for_completion_timeout(&probe->remote_done,
					 msecs_to_jiffies(IPI_WORKER_TIMEOUT_MS))) {
		probe->workers_safe_to_unload = 0;
		if (!error)
			error = -ETIMEDOUT;
		goto release_owner;
	}
	{
		int audit_error;
		unsigned int event_index;
		unsigned int owner_single_tags = 0;
		unsigned int owner_many_tags = 0;
		unsigned int observer_many_tags = 0;
		bool tags_valid = true;

		audit_error = lixnu_test_ipi_wrapper_audit_stop_cpu(
			probe->owner_cpu, &probe->owner_wrapper_report);
		if (!audit_error)
			audit_error = lixnu_test_ipi_wrapper_audit_stop_cpu(
				probe->observer_cpu,
				&probe->observer_wrapper_report);
		if (audit_error) {
			if (!error)
				error = audit_error;
		} else {
			probe->wrapper_audit_valid = true;
			if (!probe->call_depth_samples_valid) {
				if (!error)
					error = -EUCLEAN;
			}
			if (probe->owner_wrapper_report.overflow ||
			    probe->observer_wrapper_report.overflow ||
			    probe->owner_wrapper_report.count >
				LIXNU_TEST_IPI_WRAPPER_AUDIT_MAX_EVENTS ||
			    probe->observer_wrapper_report.count >
				LIXNU_TEST_IPI_WRAPPER_AUDIT_MAX_EVENTS ||
			    probe->owner_wrapper_report.cpu != probe->owner_cpu ||
			    probe->observer_wrapper_report.cpu != probe->observer_cpu)
				tags_valid = false;
			for (event_index = 0;
			     tags_valid && event_index <
				probe->owner_wrapper_report.count;
			     event_index++) {
				const struct lixnu_test_ipi_wrapper_event *event =
					&probe->owner_wrapper_report.events[event_index];

				if (!event->complete) {
					tags_valid = false;
					break;
				}
				if (event->tag == LIXNU_TEST_IPI_WRAPPER_TAG_NONE)
					continue;
				if (event->tag ==
				    LIXNU_TEST_IPI_WRAPPER_TAG_SINGLE_CALLBACK &&
				    event->vector == CALL_FUNCTION_SINGLE_VECTOR) {
					owner_single_tags++;
				} else if (event->tag ==
					   LIXNU_TEST_IPI_WRAPPER_TAG_MANY_CALLBACK &&
					   event->vector == CALL_FUNCTION_VECTOR) {
					owner_many_tags++;
				} else {
					tags_valid = false;
				}
			}
			for (event_index = 0;
			     tags_valid && event_index <
				probe->observer_wrapper_report.count;
			     event_index++) {
				const struct lixnu_test_ipi_wrapper_event *event =
					&probe->observer_wrapper_report.events[event_index];

				if (!event->complete) {
					tags_valid = false;
					break;
				}
				if (event->tag == LIXNU_TEST_IPI_WRAPPER_TAG_NONE)
					continue;
				if (event->tag ==
				    LIXNU_TEST_IPI_WRAPPER_TAG_MANY_CALLBACK &&
				    event->vector == CALL_FUNCTION_VECTOR) {
					observer_many_tags++;
				} else {
					tags_valid = false;
				}
			}
			if (!tags_valid || owner_single_tags != 1 ||
			    owner_many_tags != 1 || observer_many_tags != 1 ||
			    atomic_read(&probe->wrapper_tag_errors) != 0 ||
			    atomic_read(&probe->many_callback_owner) != 1 ||
			    atomic_read(&probe->many_callback_observer) != 1) {
				if (!error)
					error = -EUCLEAN;
			}
		}
	}
	lixnu_ipi_capture_task_context(&probe->owner_after);
	WRITE_ONCE(probe->owner_snapshots_valid, true);
	if (!error && probe->remote_error)
		error = probe->remote_error;
	if (!error && (!READ_ONCE(probe->owner_snapshots_valid) ||
		       !atomic_read(&probe->callback_seen) ||
		       !atomic_read(&probe->remote_completed) ||
		       atomic_read(&probe->callback_cpu) != probe->owner_cpu ||
		       !READ_ONCE(probe->callback_snapshots_valid)))
		error = -EUCLEAN;

	kthread_stop(probe->remote_task);
	probe->remote_task = NULL;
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
	init_completion(&lixnu_ipi_probe.many_start);
	atomic_set(&lixnu_ipi_probe.ipi_queued, 0);
	atomic_set(&lixnu_ipi_probe.callback_seen, 0);
	atomic_set(&lixnu_ipi_probe.callback_cpu, -1);
	atomic_set(&lixnu_ipi_probe.remote_completed, 0);
	atomic_set(&lixnu_ipi_probe.many_callback_owner, 0);
	atomic_set(&lixnu_ipi_probe.many_callback_observer, 0);
	atomic_set(&lixnu_ipi_probe.wrapper_tag_errors, 0);
	lixnu_ipi_probe.owner.version = LIXNU_TEST_MEDIATION_OWNER_VERSION;
	lixnu_ipi_probe.owner.cpu = LIXNU_TEST_MEDIATION_OWNER_ANY_CPU;
	lixnu_ipi_probe.workers_safe_to_unload = 1;

	owner_cpu = cpumask_first(cpu_online_mask);
	if (num_online_cpus() < 3 ||
	    lixnu_find_other_online_cpu(owner_cpu) < 0)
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
	if (READ_ONCE(lixnu_ipi_probe.owner_snapshots_valid)) {
		lixnu_ipi_log_context("owner_before",
				      &lixnu_ipi_probe.owner_before);
		lixnu_ipi_log_context("owner_irq_off",
				      &lixnu_ipi_probe.owner_irq_off);
		lixnu_ipi_log_context("owner_after",
				      &lixnu_ipi_probe.owner_after);
	}
	if (READ_ONCE(lixnu_ipi_probe.callback_snapshots_valid)) {
		lixnu_ipi_log_context("callback_entry",
				      &lixnu_ipi_probe.callback_entry);
		lixnu_ipi_log_context("callback_exit",
				      &lixnu_ipi_probe.callback_exit);
	}
	if (READ_ONCE(lixnu_ipi_probe.call_depth_samples_valid)) {
		lixnu_ipi_log_call_depth_sample(
			"worker_before_irq_restore", &lixnu_ipi_probe,
			lixnu_ipi_probe.call_depth_worker_before_restore_cpu,
			lixnu_ipi_probe.call_depth_worker_before_restore,
			lixnu_ipi_probe.call_depth_worker_before_restore_preempt_count,
			lixnu_ipi_probe.call_depth_worker_before_restore_irqs_disabled);
		lixnu_ipi_log_call_depth_sample(
			"worker_resumed", &lixnu_ipi_probe,
			lixnu_ipi_probe.call_depth_worker_resumed_cpu,
			lixnu_ipi_probe.call_depth_worker_resumed,
			lixnu_ipi_probe.call_depth_worker_resumed_preempt_count,
			lixnu_ipi_probe.call_depth_worker_resumed_irqs_disabled);
	}
	if (READ_ONCE(lixnu_ipi_probe.wrapper_audit_valid)) {
		lixnu_ipi_log_wrapper_report(
			&lixnu_ipi_probe.owner_wrapper_report);
		lixnu_ipi_log_wrapper_report(
			&lixnu_ipi_probe.observer_wrapper_report);
	}
	if (error) {
		pr_err("LIXNU_TEST_MEDIATION_IPI_PROGRESS_FAIL error=%d\n", error);
		return error;
	}

	pr_info("LIXNU_TEST_MEDIATION_IPI_PROGRESS_PASS owner_cpu=%u owner_pid=%u remote_cpu=%u observer_cpu=%u window_ns=%llu ipi_queued=1 callback_during=0 completed_during=0 callback_after=1 completed_after=1 many_callback_owner=%d many_callback_observer=%d wrapper_tag_errors=%d\n",
		lixnu_ipi_probe.owner_cpu, lixnu_ipi_probe.owner_pid,
		lixnu_ipi_probe.remote_cpu,
		lixnu_ipi_probe.observer_cpu,
		(unsigned long long)lixnu_ipi_probe.irq_off_window_ns,
		atomic_read(&lixnu_ipi_probe.many_callback_owner),
		atomic_read(&lixnu_ipi_probe.many_callback_observer),
		atomic_read(&lixnu_ipi_probe.wrapper_tag_errors));
	return 0;
}

static void __exit lixnu_ipi_progress_exit(void)
{
	pr_info("LIXNU_TEST_MEDIATION_IPI_PROGRESS_UNLOADED\n");
}

module_init(lixnu_ipi_progress_init);
module_exit(lixnu_ipi_progress_exit);
MODULE_DESCRIPTION("Disposable Linux IPI progress probe; does not execute XNU");
MODULE_LICENSE("GPL");

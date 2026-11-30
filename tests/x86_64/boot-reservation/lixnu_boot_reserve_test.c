// SPDX-License-Identifier: GPL-2.0-only
/* Disposable-VM integration test for the built-in bounded reservation. */
#include <linux/errno.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/lixnu_boot_reserve.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/sizes.h>
#include <linux/string.h>

static bool expect_absent;
module_param(expect_absent, bool, 0400);

struct reserve_attempt {
	struct completion *start;
	struct completion done;
	struct lixnu_boot_lease lease;
	int result;
};

static int reserve_attempt_thread(void *data)
{
	struct reserve_attempt *attempt = data;

	wait_for_completion(attempt->start);
	attempt->result = lixnu_boot_reserve_acquire(&attempt->lease);
	kthread_complete_and_exit(&attempt->done, 0);
}

static int test_concurrent_leases(void)
{
	struct reserve_attempt attempts[8];
	DECLARE_COMPLETION_ONSTACK(start);
	unsigned int count = 0, acquired = 0, busy = 0, i;
	int ret = 0;

	for (i = 0; i < ARRAY_SIZE(attempts); i++) {
		struct task_struct *task;

		attempts[i].start = &start;
		init_completion(&attempts[i].done);
		task = kthread_run(reserve_attempt_thread, &attempts[i], "lixnu-reserve-%u", i);
		if (IS_ERR(task)) {
			ret = PTR_ERR(task);
			break;
		}
		count++;
	}
	complete_all(&start);
	for (i = 0; i < count; i++) {
		wait_for_completion(&attempts[i].done);
		if (!attempts[i].result)
			acquired++;
		else if (attempts[i].result == -EBUSY)
			busy++;
		else
			ret = -EINVAL;
	}
	if (count != ARRAY_SIZE(attempts) || acquired != 1 || busy != count - 1)
		ret = -EINVAL;
	for (i = 0; i < count; i++)
		if (!attempts[i].result && lixnu_boot_reserve_release(&attempts[i].lease))
			ret = -EINVAL;
	return ret;
}

static int count_guarded_operation(void *context)
{
	unsigned int *count = context;

	(*count)++;
	return 0;
}

static int fail_guarded_operation(void *context)
{
	unsigned int *count = context;

	(*count)++;
	return -EIO;
}

struct guarded_race {
	struct completion start, entered, done;
	struct lixnu_boot_lease lease;
	struct task_struct *task;
	int result;
	bool observed_blocked;
};

static int guarded_race_thread(void *context)
{
	struct guarded_race *race = context;

	wait_for_completion(&race->start);
	complete(&race->entered);
	race->result = lixnu_boot_reserve_acquire(&race->lease);
	kthread_complete_and_exit(&race->done, 0);
}

static int guarded_race_cleanup(void *context)
{
	struct guarded_race *race = context;
	unsigned long deadline = jiffies + msecs_to_jiffies(5000);

	complete(&race->start);
	wait_for_completion(&race->entered);
	while (time_before(jiffies, deadline)) {
		if (completion_done(&race->done))
			return -EINVAL;
		/* After entered, the next blocking point is provider mutex_lock(). */
		if (READ_ONCE(race->task->__state) == TASK_UNINTERRUPTIBLE) {
			race->observed_blocked = true;
			return 0;
		}
		usleep_range(1000, 2000);
	}
	return -ETIMEDOUT;
}

static int test_guarded_finish_race(void)
{
	struct guarded_race race = {};
	struct lixnu_boot_lease lease;
	struct task_struct *task;
	int ret;

	init_completion(&race.start);
	init_completion(&race.entered);
	init_completion(&race.done);
	ret = lixnu_boot_reserve_acquire(&lease);
	if (ret)
		return ret;
	task = kthread_run(guarded_race_thread, &race, "lixnu-finish-race");
	if (IS_ERR(task)) {
		lixnu_boot_reserve_release(&lease);
		return PTR_ERR(task);
	}
	get_task_struct(task);
	race.task = task;
	ret = lixnu_boot_reserve_finish(&lease, guarded_race_cleanup, &race);
	/* Also unblock the worker if a regression skips the callback entirely. */
	complete_all(&race.start);
	wait_for_completion(&race.done);
	put_task_struct(task);
	if (!race.result)
		lixnu_boot_reserve_release(&race.lease);
	if (ret)
		lixnu_boot_reserve_release(&lease);
	return ret || !race.observed_blocked || race.result ? -EINVAL : 0;
}

static int test_guarded_operations(void)
{
	struct lixnu_boot_lease lease, stale, probe;
	unsigned int calls = 0;
	int ret;

	ret = lixnu_boot_reserve_acquire(&lease);
	if (ret)
		return ret;
	stale = lease;
	stale.generation++;
	if (lixnu_boot_reserve_run(&lease, NULL, NULL) != -EINVAL ||
	    lixnu_boot_reserve_finish(&lease, NULL, NULL) != -EINVAL ||
	    lixnu_boot_reserve_run(&stale, count_guarded_operation, &calls) != -ESTALE ||
	    lixnu_boot_reserve_finish(&stale, count_guarded_operation, &calls) != -ESTALE ||
	    calls || lixnu_boot_reserve_acquire(&probe) != -EBUSY) {
		ret = -EINVAL;
		goto release;
	}
	if (lixnu_boot_reserve_run(&lease, count_guarded_operation, &calls) ||
	    calls != 1 || lixnu_boot_reserve_acquire(&probe) != -EBUSY ||
	    lixnu_boot_reserve_finish(&lease, fail_guarded_operation, &calls) != -EIO ||
	    calls != 2 || lixnu_boot_reserve_acquire(&probe) != -EBUSY) {
		ret = -EINVAL;
		goto release;
	}
	ret = lixnu_boot_reserve_finish(&lease, count_guarded_operation, &calls);
	if (ret || calls != 3 ||
	    lixnu_boot_reserve_finish(&lease, count_guarded_operation, &calls) != -ESTALE ||
	    calls != 3)
		return -EINVAL;
	ret = lixnu_boot_reserve_acquire(&probe);
	if (ret)
		return ret;
	return lixnu_boot_reserve_release(&probe);
release:
	lixnu_boot_reserve_release(&lease);
	return ret;
}

static int __init lixnu_reserve_test_init(void)
{
	struct lixnu_boot_lease first, second, invalid;
	unsigned long pfn, end_pfn;
	void *mapping;
	int ret;

	ret = lixnu_boot_reserve_acquire(&first);
	if (expect_absent) {
		if (ret != -ENODEV)
			return -EINVAL;
		pr_info("LIXNU_BOOT_RESERVE_ABSENT_PASS\n");
		return 0;
	}
	if (ret)
		return ret;
	if (first.start < PAGE_SIZE || first.start % SZ_2M ||
	    first.size != SZ_128M || first.start > 0x3e800000ULL - first.size ||
	    !first.generation) {
		ret = -ERANGE;
		goto release_first;
	}
	ret = lixnu_boot_reserve_acquire(&second);
	if (ret != -EBUSY) {
		ret = -EINVAL;
		goto release_first;
	}
	invalid = first;
	invalid.generation++;
	if (lixnu_boot_reserve_release(&invalid) != -ESTALE ||
	    lixnu_boot_reserve_acquire(&second) != -EBUSY) {
		ret = -EINVAL;
		goto release_first;
	}
	invalid = first;
	invalid.size -= PAGE_SIZE;
	if (lixnu_boot_reserve_release(&invalid) != -ESTALE ||
	    lixnu_boot_reserve_acquire(&second) != -EBUSY) {
		ret = -EINVAL;
		goto release_first;
	}
	end_pfn = (first.start + first.size) >> PAGE_SHIFT;
	for (pfn = first.start >> PAGE_SHIFT; pfn < end_pfn; pfn++) {
		if (!pfn_valid(pfn) || !PageReserved(pfn_to_page(pfn))) {
			ret = -EFAULT;
			goto release_first;
		}
	}
	mapping = memremap(first.start, first.size, MEMREMAP_WB);
	if (!mapping) {
		ret = -ENOMEM;
		goto release_first;
	}
	memset(mapping, 0xa5, first.size);
	if (memchr_inv(mapping, 0xa5, first.size))
		ret = -EIO;
	else
		ret = 0;
	memset(mapping, 0, first.size);
	memunmap(mapping);
	if (ret)
		goto release_first;
	ret = lixnu_boot_reserve_release(&first);
	if (ret)
		return ret;
	if (lixnu_boot_reserve_release(&first) != -ESTALE)
		return -EINVAL;
	ret = lixnu_boot_reserve_acquire(&second);
	if (ret)
		return ret;
	if (second.start != first.start || second.size != first.size ||
	    second.generation == first.generation ||
	    lixnu_boot_reserve_release(&first) != -ESTALE) {
		lixnu_boot_reserve_release(&second);
		return -EINVAL;
	}
	mapping = memremap(second.start, second.size, MEMREMAP_WB);
	if (!mapping) {
		lixnu_boot_reserve_release(&second);
		return -ENOMEM;
	}
	ret = memchr_inv(mapping, 0, second.size) ? -EIO : 0;
	memunmap(mapping);
	if (ret) {
		lixnu_boot_reserve_release(&second);
		return ret;
	}
	ret = lixnu_boot_reserve_release(&second);
	if (ret)
		return ret;
	ret = test_concurrent_leases();
	if (ret)
		return ret;
	ret = test_guarded_operations();
	if (ret)
		return ret;
	ret = test_guarded_finish_race();
	if (ret)
		return ret;
	pr_info("LIXNU_BOOT_RESERVE_GUARDED_PASS stale=refused failed=retained finish=released race=verified\n");
	pr_info("LIXNU_BOOT_RESERVE_PASS base=%#llx bytes=%llu pages=%lu exclusive=verified concurrent=verified stale=refused\n",
		(unsigned long long)first.start, (unsigned long long)first.size,
		(unsigned long)(first.size >> PAGE_SHIFT));
	return 0;
release_first:
	lixnu_boot_reserve_release(&first);
	return ret;
}

static void __exit lixnu_reserve_test_exit(void) { }
module_init(lixnu_reserve_test_init);
module_exit(lixnu_reserve_test_exit);
MODULE_LICENSE("GPL");

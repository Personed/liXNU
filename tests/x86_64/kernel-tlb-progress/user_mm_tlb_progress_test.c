// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "lixnu_user_mm_tlb_progress_abi.h"

#define USER_MM_IRQ_OFF_WINDOW_NS 100000000ULL
#define USER_MM_MIN_BLOCK_NS (USER_MM_IRQ_OFF_WINDOW_NS / 2)
#define USER_MM_WAIT_TIMEOUT_NS 10000000000ULL
#define USER_MM_UNMAP_LENGTH (4U * 1024U * 1024U)

struct target_args {
	int fd;
	void *mapping;
	size_t length;
	size_t page_size;
	int owner_cpu;
	int target_cpu;
	int owner_pid;
	int error;
	atomic_int done;
};

static uint64_t monotonic_ns(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now))
		return 0;
	return (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
}

static int get_cpu_pair(int *owner_cpu, int *target_cpu)
{
	cpu_set_t allowed;
	int found = 0;

	CPU_ZERO(&allowed);
	if (sched_getaffinity(0, sizeof(allowed), &allowed))
		return errno;
	for (int cpu = 0; cpu < CPU_SETSIZE && found < 2; cpu++) {
		if (!CPU_ISSET(cpu, &allowed))
			continue;
		if (!found)
			*owner_cpu = cpu;
		else
			*target_cpu = cpu;
		found++;
	}
	return found == 2 ? 0 : EOPNOTSUPP;
}

static void *target_thread(void *opaque)
{
	struct target_args *args = opaque;
	cpu_set_t affinity;
	struct lixnu_user_mm_tlb_request request;
	int error;

	CPU_ZERO(&affinity);
	CPU_SET(args->target_cpu, &affinity);
	error = pthread_setaffinity_np(pthread_self(), sizeof(affinity), &affinity);
	if (error) {
		args->error = error;
		goto done;
	}
	for (size_t offset = 0; offset < args->length; offset += args->page_size)
		((volatile unsigned char *)args->mapping)[offset] =
			(unsigned char)(offset / args->page_size);

	request.address = (__u64)(uintptr_t)args->mapping;
	request.owner_pid = (__u32)args->owner_pid;
	request.owner_cpu = (__u32)args->owner_cpu;
	request.target_cpu = (__u32)args->target_cpu;
	request.reserved = 0;
	if (ioctl(args->fd, LIXNU_USER_MM_TLB_TARGET, &request))
		args->error = errno;

done:
	atomic_store_explicit(&args->done, 1, memory_order_release);
	return NULL;
}

static int wait_for_target_ready(int fd, struct target_args *args,
				 struct lixnu_user_mm_tlb_status *status)
{
	uint64_t deadline = monotonic_ns() + USER_MM_WAIT_TIMEOUT_NS;

	while (monotonic_ns() < deadline) {
		if (ioctl(fd, LIXNU_USER_MM_TLB_GET_STATUS, status))
			return errno;
		if (status->target_ready && status->irq_off)
			return 0;
		if (atomic_load_explicit(&args->done, memory_order_acquire))
			return args->error ? args->error : EIO;
		usleep(1000);
	}
	return ETIMEDOUT;
}

static int run_case(int fd, int owner_cpu, int target_cpu, size_t page_size,
		    const char *operation)
{
	struct lixnu_user_mm_tlb_status status = { 0 };
	struct target_args args = { 0 };
	pthread_t target;
	cpu_set_t owner_affinity;
	uint64_t start_ns = 0, operation_end_ns = 0, elapsed_ns = 0;
	size_t length = !strcmp(operation, "munmap") ?
		USER_MM_UNMAP_LENGTH : page_size;
	bool unmapped = false;
	void *mapping;
	int error, join_error;

	mapping = mmap(NULL, length, PROT_READ | PROT_WRITE,
		       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mapping == MAP_FAILED)
		return errno;
	if (!strcmp(operation, "munmap") &&
	    madvise(mapping, length, MADV_NOHUGEPAGE) && errno != EINVAL) {
		error = errno;
		goto cleanup;
	}

	CPU_ZERO(&owner_affinity);
	CPU_SET(owner_cpu, &owner_affinity);
	error = pthread_setaffinity_np(pthread_self(), sizeof(owner_affinity),
				       &owner_affinity);
	if (error)
		goto cleanup;
	if (ioctl(fd, LIXNU_USER_MM_TLB_RESET)) {
		error = errno;
		goto cleanup;
	}

	args.fd = fd;
	args.mapping = mapping;
	args.length = length;
	args.page_size = page_size;
	args.owner_cpu = owner_cpu;
	args.target_cpu = target_cpu;
	args.owner_pid = (int)syscall(SYS_gettid);
	if (args.owner_pid <= 0) {
		error = errno ? errno : EINVAL;
		goto cleanup;
	}
	atomic_init(&args.done, 0);
	error = pthread_create(&target, NULL, target_thread, &args);
	if (error)
		goto cleanup;

	error = wait_for_target_ready(fd, &args, &status);
	if (error)
		goto join_target;
	if (ioctl(fd, LIXNU_USER_MM_TLB_START_OWNER)) {
		error = errno;
		goto join_target;
	}

	start_ns = monotonic_ns();
	if (!strcmp(operation, "mprotect")) {
		if (mprotect(mapping, page_size, PROT_NONE)) {
			error = errno;
			goto join_target;
		}
		operation_end_ns = monotonic_ns();
	} else {
		if (munmap(mapping, length)) {
			error = errno;
			goto join_target;
		}
		operation_end_ns = monotonic_ns();
		unmapped = true;
	}
	elapsed_ns = operation_end_ns - start_ns;
	error = 0;

join_target:
	join_error = pthread_join(target, NULL);
	if (join_error && !error)
		error = join_error;
	if (!error && args.error)
		error = args.error;
	if (ioctl(fd, LIXNU_USER_MM_TLB_GET_STATUS, &status) && !error)
		error = errno;
	if (!error && (!status.target_done || status.target_error ||
		       !status.call_ipi_vector ||
		       status.owner_cpu != (__u32)owner_cpu ||
		       status.target_cpu != (__u32)target_cpu ||
		       status.freed_tables !=
			   (!strcmp(operation, "munmap") ? 1 : 0) ||
		       status.irq_off_window_ns < USER_MM_MIN_BLOCK_NS ||
		       elapsed_ns < USER_MM_MIN_BLOCK_NS ||
		       !status.irq_off_window_end_monotonic_ns ||
		       operation_end_ns < status.irq_off_window_end_monotonic_ns))
		error = EPROTO;
	if (!error)
		printf("LIXNU_TEST_USER_MM_TLB_PROGRESS_PASS operation=%s owner_cpu=%d target_cpu=%d call_ipi_vector=%#x freed_tables=%d irq_off_window_ns=%llu irq_off_window_end_monotonic_ns=%llu operation_ns=%llu completed_after_irq_restore=1\n",
		       operation, owner_cpu, target_cpu, status.call_ipi_vector,
		       status.freed_tables,
		       (unsigned long long)status.irq_off_window_ns,
		       (unsigned long long)status.irq_off_window_end_monotonic_ns,
		       (unsigned long long)elapsed_ns);

cleanup:
	if (!unmapped && munmap(mapping, length) && !error)
		error = errno;
	return error;
}

int main(void)
{
	cpu_set_t owner_affinity;
	long page_size;
	int owner_cpu = -1, target_cpu = -1, fd, error;

	error = get_cpu_pair(&owner_cpu, &target_cpu);
	if (error) {
		fprintf(stderr, "user-mm TLB probe needs two allowed CPUs: %s\n",
			strerror(error));
		return 1;
	}
	CPU_ZERO(&owner_affinity);
	CPU_SET(owner_cpu, &owner_affinity);
	error = pthread_setaffinity_np(pthread_self(), sizeof(owner_affinity),
				       &owner_affinity);
	if (error) {
		fprintf(stderr, "pin owner to CPU %d: %s\n", owner_cpu,
			strerror(error));
		return 1;
	}
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0) {
		fprintf(stderr, "could not determine base page size\n");
		return 1;
	}
	fd = open("/dev/lixnu-user-mm-tlb-progress", O_RDONLY);
	if (fd < 0) {
		perror("open user-mm TLB probe device");
		return 1;
	}
	for (int i = 0; i < 2; i++) {
		const char *operation = i == 0 ? "mprotect" : "munmap";

		error = run_case(fd, owner_cpu, target_cpu, (size_t)page_size,
				 operation);
		if (error) {
			fprintf(stderr,
				"user-mm TLB %s failed owner_cpu=%d target_cpu=%d: %s\n",
				operation, owner_cpu, target_cpu, strerror(error));
			close(fd);
			return 1;
		}
	}
	if (close(fd)) {
		perror("close user-mm TLB probe device");
		return 1;
	}
	puts("LIXNU_TEST_USER_MM_TLB_PROGRESS_ALL_PASS");
	return 0;
}

// SPDX-License-Identifier: GPL-2.0-only
/* Userspace checks for the disposable Linux mediation owner token. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "lixnu_test_mediation_uapi.h"

static long call_test_syscall(unsigned long *rdx_out)
{
	register unsigned long rax __asm__("rax") =
		LIXNU_TEST_MEDIATION_SYSCALL_NR;
	register unsigned long rdx __asm__("rdx") = LIXNU_TEST_MEDIATION_ARG3;

	__asm__ volatile("syscall"
			 : "+a"(rax), "+d"(rdx)
			 : "D"(LIXNU_TEST_MEDIATION_ARG1),
			   "S"(LIXNU_TEST_MEDIATION_ARG2)
			 : "rcx", "r11", "memory");
	*rdx_out = rdx;
	return (long)rax;
}

static int choose_two_cpus(int *owner_cpu, int *other_cpu,
			   cpu_set_t *original_affinity)
{
	int found = 0, cpu;

	if (sched_getaffinity(0, sizeof(*original_affinity), original_affinity))
		return -1;
	for (cpu = 0; cpu < CPU_SETSIZE; cpu++) {
		if (!CPU_ISSET(cpu, original_affinity))
			continue;
		if (!found)
			*owner_cpu = cpu;
		else {
			*other_cpu = cpu;
			return 0;
		}
		found++;
	}
	errno = ENODEV;
	return -1;
}

static int pin_to_cpu(int cpu)
{
	cpu_set_t affinity;

	CPU_ZERO(&affinity);
	CPU_SET(cpu, &affinity);
	if (sched_setaffinity(0, sizeof(affinity), &affinity))
		return -1;
	if (sched_getcpu() != cpu) {
		errno = EXDEV;
		return -1;
	}
	return 0;
}

static void owner_token_init(struct lixnu_test_mediation_owner_token *owner)
{
	memset(owner, 0, sizeof(*owner));
	owner->version = LIXNU_TEST_MEDIATION_OWNER_VERSION;
	owner->cpu = LIXNU_TEST_MEDIATION_OWNER_ANY_CPU;
}

static int expect_ioctl_error(int fd, unsigned int command,
			      struct lixnu_test_mediation_owner_token *owner,
			      int expected_error)
{
	int result;

	errno = 0;
	result = ioctl(fd, command, owner);
	if (result == -1 && errno == expected_error)
		return 0;
	fprintf(stderr, "ioctl %#x returned %d errno=%d, expected errno=%d\n",
		command, result, errno, expected_error);
	return -1;
}

static int expect_routed_syscall(int routed)
{
	unsigned long rdx = 0;
	long result = call_test_syscall(&rdx);

	if (routed) {
		if ((unsigned long)result == LIXNU_TEST_MEDIATION_RETURN_RAX &&
		    rdx == LIXNU_TEST_MEDIATION_RETURN_RDX)
			return 0;
		fprintf(stderr, "owned syscall returned %#lx/%#lx\n",
			(unsigned long)result, rdx);
		return -1;
	}
	if (result == -ENOSYS && rdx == LIXNU_TEST_MEDIATION_ARG3)
		return 0;
	fprintf(stderr, "unowned syscall returned %#lx/%#lx\n",
		(unsigned long)result, rdx);
	return -1;
}

static int claim_owner(int fd, struct lixnu_test_mediation_owner_token *owner)
{
	owner_token_init(owner);
	if (ioctl(fd, LIXNU_TEST_MEDIATION_IOCTL_CLAIM, owner)) {
		perror("claim mediation owner");
		return -1;
	}
	if (!owner->generation || owner->cpu == LIXNU_TEST_MEDIATION_OWNER_ANY_CPU) {
		fprintf(stderr, "claim returned an invalid owner token\n");
		return -1;
	}
	return 0;
}

static int test_loaded_owner(void)
{
	cpu_set_t original_affinity;
	struct lixnu_test_mediation_owner_token invalid, first, second, stale;
	struct lixnu_test_mediation_owner_token close_owner, after_close;
	int owner_cpu = -1, other_cpu = -1, fd, child_fd, status = 0;
	pid_t child;

	if (choose_two_cpus(&owner_cpu, &other_cpu, &original_affinity)) {
		perror("need two allowed CPUs for owner test");
		return 1;
	}
	if (pin_to_cpu(owner_cpu)) {
		perror("pin owner task");
		return 1;
	}
	fd = open("/dev/lixnu_test_mediation", O_RDWR);
	if (fd < 0) {
		perror("open mediation device");
		goto restore_affinity;
	}

	owner_token_init(&invalid);
	invalid.version = 0;
	if (expect_ioctl_error(fd, LIXNU_TEST_MEDIATION_IOCTL_CLAIM,
			       &invalid, EPROTO))
		goto close_device;
	if (claim_owner(fd, &first))
		goto close_device;
	if (first.cpu != (unsigned int)owner_cpu) {
		fprintf(stderr, "claim CPU %u did not match pinned CPU %d\n",
			first.cpu, owner_cpu);
		goto close_device;
	}
	if (syscall(SYS_getpid) != getpid() || expect_routed_syscall(1))
		goto close_device;

	child = fork();
	if (child < 0) {
		perror("fork owner test");
		goto close_device;
	}
	if (!child) {
		struct lixnu_test_mediation_owner_token contender, inherited = first;

		child_fd = open("/dev/lixnu_test_mediation", O_RDWR);
		if (child_fd < 0)
			_exit(10);
		owner_token_init(&contender);
		if (expect_ioctl_error(child_fd, LIXNU_TEST_MEDIATION_IOCTL_CLAIM,
				       &contender, EBUSY))
			_exit(11);
		if (close(child_fd))
			_exit(12);
		if (expect_routed_syscall(0))
			_exit(13);
		if (expect_ioctl_error(fd, LIXNU_TEST_MEDIATION_IOCTL_RELEASE,
				       &inherited, EPERM))
			_exit(14);
		_exit(0);
	}
	if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
	    WEXITSTATUS(status)) {
		fprintf(stderr, "non-owner task check failed (status %#x)\n", status);
		goto close_device;
	}

	if (pin_to_cpu(other_cpu)) {
		perror("move owner task away from claimed CPU");
		goto close_device;
	}
	if (expect_routed_syscall(0))
		goto close_device;
	if (pin_to_cpu(owner_cpu)) {
		perror("restore owner CPU");
		goto close_device;
	}
	if (expect_routed_syscall(1))
		goto close_device;

	if (ioctl(fd, LIXNU_TEST_MEDIATION_IOCTL_RELEASE, &first)) {
		perror("release first owner");
		goto close_device;
	}
	if (expect_ioctl_error(fd, LIXNU_TEST_MEDIATION_IOCTL_RELEASE,
			       &first, ESTALE))
		goto close_device;
	if (claim_owner(fd, &second))
		goto close_device;
	if (second.generation <= first.generation || second.cpu != first.cpu) {
		fprintf(stderr, "owner generation did not advance monotonically\n");
		goto close_device;
	}
	stale = first;
	if (expect_ioctl_error(fd, LIXNU_TEST_MEDIATION_IOCTL_RELEASE,
			       &stale, ESTALE) || expect_routed_syscall(1))
		goto close_device;
	if (ioctl(fd, LIXNU_TEST_MEDIATION_IOCTL_RELEASE, &second)) {
		perror("release second owner");
		goto close_device;
	}
	if (expect_ioctl_error(fd, LIXNU_TEST_MEDIATION_IOCTL_RELEASE,
			       &second, ESTALE))
		goto close_device;
	if (expect_routed_syscall(0))
		goto close_device;
	if (syscall(SYS_getpid) != getpid()) {
		fprintf(stderr, "ordinary Linux syscall failed after owner release\n");
		goto close_device;
	}
	if (claim_owner(fd, &close_owner))
		goto close_device;
	if (close_owner.generation <= second.generation) {
		fprintf(stderr, "owner generation did not advance before close cleanup\n");
		goto close_device;
	}
	if (expect_routed_syscall(1))
		goto close_device;
	if (close(fd)) {
		perror("close mediation device");
		fd = -1;
		goto restore_affinity;
	}
	fd = -1;
	if (expect_routed_syscall(0))
		goto restore_affinity;
	fd = open("/dev/lixnu_test_mediation", O_RDWR);
	if (fd < 0) {
		perror("reopen mediation device after active-owner close");
		goto restore_affinity;
	}
	if (claim_owner(fd, &after_close))
		goto close_device;
	if (after_close.generation <= close_owner.generation) {
		fprintf(stderr, "owner close did not leave a fresh generation available\n");
		goto close_device;
	}
	if (expect_routed_syscall(1))
		goto close_device;
	if (ioctl(fd, LIXNU_TEST_MEDIATION_IOCTL_RELEASE, &after_close)) {
		perror("release owner after close cleanup");
		goto close_device;
	}
	if (expect_ioctl_error(fd, LIXNU_TEST_MEDIATION_IOCTL_RELEASE,
			       &after_close, ESTALE) || expect_routed_syscall(0))
		goto close_device;
	if (close(fd)) {
		perror("close reopened mediation device");
		fd = -1;
		goto restore_affinity;
	}
	fd = -1;
	if (sched_setaffinity(0, sizeof(original_affinity), &original_affinity)) {
		perror("restore process affinity");
		return 1;
	}
	puts("LIXNU_TEST_MEDIATION_OWNER_PASS");
	return 0;

close_device:
	if (fd >= 0)
		close(fd);
restore_affinity:
	sched_setaffinity(0, sizeof(original_affinity), &original_affinity);
	return 1;
}

int main(int argc, char **argv)
{
	unsigned long rdx = 0;
	long result;

	if (argc != 2) {
		fprintf(stderr, "usage: %s loaded|unloaded\n", argv[0]);
		return 2;
	}
	if (syscall(SYS_getpid) != getpid()) {
		fprintf(stderr, "ordinary getpid syscall failed\n");
		return 1;
	}
	if (strcmp(argv[1], "loaded") == 0) {
		if (test_loaded_owner())
			return 1;
		puts("LIXNU_TEST_MEDIATION_USER_LOADED_PASS");
		return 0;
	}
	if (strcmp(argv[1], "unloaded") == 0) {
		result = call_test_syscall(&rdx);
		if (result != -ENOSYS || rdx != LIXNU_TEST_MEDIATION_ARG3) {
			fprintf(stderr, "unregistered syscall returned %#lx/%#lx\n",
				(unsigned long)result, rdx);
			return 1;
		}
		puts("LIXNU_TEST_MEDIATION_USER_UNLOADED_PASS");
		return 0;
	}
	fprintf(stderr, "unknown mode: %s\n", argv[1]);
	return 2;
}

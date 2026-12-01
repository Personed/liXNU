// SPDX-License-Identifier: GPL-2.0-only
/* Userspace half of the disposable Linux syscall-dispatch proof. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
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

	result = call_test_syscall(&rdx);
	if (strcmp(argv[1], "loaded") == 0) {
		if ((unsigned long)result != LIXNU_TEST_MEDIATION_RETURN_RAX ||
		    rdx != LIXNU_TEST_MEDIATION_RETURN_RDX) {
			fprintf(stderr, "registered syscall returned %#lx/%#lx\n",
				(unsigned long)result, rdx);
			return 1;
		}
		puts("LIXNU_TEST_MEDIATION_USER_LOADED_PASS");
		return 0;
	}
	if (strcmp(argv[1], "unloaded") == 0) {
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

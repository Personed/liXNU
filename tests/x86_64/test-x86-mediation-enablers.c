// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <errno.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/prctl.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/ucontext.h>
#include <sys/wait.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "../../fki-ko/fki_x86_64_darwin_syscall.h"

#ifndef PR_SET_SYSCALL_USER_DISPATCH
#define PR_SET_SYSCALL_USER_DISPATCH 59
#endif
#ifndef PR_SYS_DISPATCH_ON
#define PR_SYS_DISPATCH_ON 1
#endif
#ifndef PR_SYS_DISPATCH_OFF
#define PR_SYS_DISPATCH_OFF 0
#endif
#ifndef SYSCALL_DISPATCH_FILTER_ALLOW
#define SYSCALL_DISPATCH_FILTER_ALLOW 0
#endif
#ifndef SYSCALL_DISPATCH_FILTER_BLOCK
#define SYSCALL_DISPATCH_FILTER_BLOCK 1
#endif
#ifndef SYS_USER_DISPATCH
#define SYS_USER_DISPATCH 2
#endif

#define X86_SYS_getpid 39
#define FOREIGN_BSD_WRITE_NR 0x2000004
#define SECCOMP_MAGIC_RESULT 0x516d6564
#define SUD_WRITE_RESULT 0x1234567887654321ULL
#define DARWIN_EFAULT 14
#define SUD_TEST_FLAGS (FKI_X86_RFLAGS_CF | FKI_X86_RFLAGS_ZF | FKI_X86_RFLAGS_SF)
#define STRINGIFY_INNER(x) #x
#define STRINGIFY(x) STRINGIFY_INNER(x)

typedef long (*syscall_page_fn)(void);

static volatile char sud_selector = SYSCALL_DISPATCH_FILTER_BLOCK;
static volatile sig_atomic_t sud_count;

struct sud_reply {
	fki_u64 rax, rdx, rflags;
};

_Static_assert(offsetof(struct sud_reply, rax) == 0, "SUD reply RAX offset");
_Static_assert(offsetof(struct sud_reply, rdx) == 8, "SUD reply RDX offset");
_Static_assert(offsetof(struct sud_reply, rflags) == 16, "SUD reply flags offset");

/* The seventh SysV argument is the address of the result record. */
extern void sud_darwin_write(fki_u64, fki_u64, fki_u64, fki_u64, fki_u64,
			     fki_u64, struct sud_reply *);
extern const unsigned char sud_darwin_resume[];

__asm__(
	".pushsection .text\n"
	".type sud_darwin_write,@function\n"
	"sud_darwin_write:\n\t"
	"movq %rcx,%r10\n\t"
	"cmpq $2,%rdi\n\t" /* fd 1 sets CF/SF, fd 2 sets ZF. */
	"movl $" STRINGIFY(FOREIGN_BSD_WRITE_NR) ",%eax\n\t"
	"syscall\n"
	"sud_darwin_resume:\n\t"
	"movq 8(%rsp),%rdi\n\t"
	"movq %rax,0(%rdi)\n\t"
	"movq %rdx,8(%rdi)\n\t"
	"pushfq\n\t"
	"popq 16(%rdi)\n\t"
	"ret\n"
	".size sud_darwin_write,.-sud_darwin_write\n"
	".popsection\n");

static const fki_u64 sud_args[] = {
	0x200000002, 0x300000003, 0x400000004, 0x500000005, 0x600000006,
};

static void emit_syscall_fn(unsigned char *page, unsigned int nr)
{
	/* mov $nr,%eax ; syscall ; ret */
	page[0] = 0xb8;
	memcpy(page + 1, &nr, sizeof(nr));
	page[5] = 0x0f;
	page[6] = 0x05;
	page[7] = 0xc3;
}

static void sud_handler(int sig, siginfo_t *info, void *uctx)
{
	greg_t *g = ((ucontext_t *)uctx)->uc_mcontext.gregs;
	struct fki_x86_darwin_syscall_regs regs = {
		.rax = g[REG_RAX],
		.rdi = g[REG_RDI],
		.rsi = g[REG_RSI],
		.rdx = g[REG_RDX],
		.r10 = g[REG_R10],
		.r8 = g[REG_R8],
		.r9 = g[REG_R9],
		.rflags = g[REG_EFL],
	};
	struct fki_x86_darwin_syscall call;
	size_t i;
	int error;

	/* Permit the Linux signal restorer and the probe's failure exit. */
	sud_selector = SYSCALL_DISPATCH_FILTER_ALLOW;
	if (sig != SIGSYS || info->si_code != SYS_USER_DISPATCH ||
	    info->si_arch != AUDIT_ARCH_X86_64 ||
	    info->si_syscall != FOREIGN_BSD_WRITE_NR ||
	    (uintptr_t)info->si_call_addr != (uintptr_t)sud_darwin_resume ||
	    (uintptr_t)g[REG_RIP] != (uintptr_t)sud_darwin_resume ||
	    fki_x86_darwin_syscall_decode(&regs, &call) ||
	    call.class != FKI_X86_DARWIN_SYSCALL_BSD || call.number != 4 ||
	    sud_count >= 2 || call.args[0] != (fki_u64)sud_count + 1)
		_exit(90);
	for (i = 0; i < sizeof(sud_args) / sizeof(sud_args[0]); i++)
		if (call.args[i + 1] != sud_args[i])
			_exit(91);
	error = sud_count == 0 ? 0 : DARWIN_EFAULT;
	if ((regs.rflags & SUD_TEST_FLAGS) !=
	    (error ? FKI_X86_RFLAGS_ZF : (FKI_X86_RFLAGS_CF | FKI_X86_RFLAGS_SF)))
		_exit(92);
	if (fki_x86_darwin_bsd_complete(&regs, FKI_X86_DARWIN_BSD_RET_U64,
					SUD_WRITE_RESULT, 0, error))
		_exit(93);
	g[REG_RAX] = regs.rax;
	g[REG_RDX] = regs.rdx;
	g[REG_EFL] = regs.rflags;
	sud_count++;
}

static int test_syscall_user_dispatch(void)
{
	long page_size = sysconf(_SC_PAGESIZE);
	unsigned char *allowed;
	struct sigaction action;
	long expected_pid = getpid();
	struct sud_reply reply;

	if (page_size <= 0)
		return 10;
	allowed = mmap(NULL, page_size, PROT_READ | PROT_WRITE | PROT_EXEC,
		       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (allowed == MAP_FAILED) {
		perror("mmap");
		return 11;
	}
	emit_syscall_fn(allowed, X86_SYS_getpid);

	memset(&action, 0, sizeof(action));
	action.sa_sigaction = sud_handler;
	action.sa_flags = SA_SIGINFO;
	sigemptyset(&action.sa_mask);
	if (sigaction(SIGSYS, &action, NULL) != 0) {
		perror("sigaction");
		return 12;
	}

	sud_selector = SYSCALL_DISPATCH_FILTER_BLOCK;
	if (prctl(PR_SET_SYSCALL_USER_DISPATCH, PR_SYS_DISPATCH_ON,
		  (unsigned long)allowed, (unsigned long)page_size,
		  (void *)&sud_selector, 0) != 0) {
		if (errno == EINVAL || errno == ENOSYS) {
			fprintf(stderr, "SKIP: syscall user dispatch unavailable\n");
			return 77;
		}
		perror("prctl(PR_SET_SYSCALL_USER_DISPATCH)");
		return 13;
	}

	if (((syscall_page_fn)allowed)() != expected_pid || sud_count != 0)
		return 14;
	sud_darwin_write(1, sud_args[0], sud_args[1], sud_args[2], sud_args[3],
			 sud_args[4], &reply);
	if (sud_count != 1 || reply.rax != SUD_WRITE_RESULT || reply.rdx != 0 ||
	    (reply.rflags & SUD_TEST_FLAGS) != FKI_X86_RFLAGS_SF)
		return 15;

	sud_selector = SYSCALL_DISPATCH_FILTER_BLOCK;
	if (((syscall_page_fn)allowed)() != expected_pid || sud_count != 1)
		return 16;
	sud_darwin_write(2, sud_args[0], sud_args[1], sud_args[2], sud_args[3],
			 sud_args[4], &reply);
	if (sud_count != 2 || reply.rax != DARWIN_EFAULT ||
	    reply.rdx != sud_args[1] ||
	    (reply.rflags & SUD_TEST_FLAGS) != (FKI_X86_RFLAGS_CF | FKI_X86_RFLAGS_ZF))
		return 17;

	sud_selector = SYSCALL_DISPATCH_FILTER_ALLOW;
	if (prctl(PR_SET_SYSCALL_USER_DISPATCH, PR_SYS_DISPATCH_OFF, 0, 0, 0, 0) != 0)
		return 19;
	if (munmap(allowed, page_size) != 0)
		return 20;
	printf("SUD_PASS nr=0x%x direct_pid=%ld\n", FOREIGN_BSD_WRITE_NR, expected_pid);
	puts("SUD_DARWIN_REPLY_PASS success=rax64,rdx0,cf0 error=errno,rdx_saved,cf1");
	return 0;
}

static int install_seccomp_listener(unsigned long foreign_nr)
{
	struct sock_filter filter[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, foreign_nr, 0, 1),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
	};
	struct sock_fprog prog = {
		.len = (unsigned short)(sizeof(filter) / sizeof(filter[0])),
		.filter = filter,
	};

	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
		return -1;
	return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER,
		       SECCOMP_FILTER_FLAG_NEW_LISTENER, &prog);
}

static long raw_syscall0(unsigned long nr)
{
	long ret;
	register long r10 __asm__("r10") = 0;
	register long r8 __asm__("r8") = 0;
	register long r9 __asm__("r9") = 0;

	__asm__ volatile("syscall"
			 : "=a"(ret)
			 : "a"(nr), "D"(0), "S"(0), "d"(0), "r"(r10), "r"(r8), "r"(r9)
			 : "rcx", "r11", "memory");
	return ret;
}

static int test_seccomp_user_notification(void)
{
	int listener;
	pid_t child;
	int status;
	struct seccomp_notif request;
	struct seccomp_notif_resp response;

	listener = install_seccomp_listener(FOREIGN_BSD_WRITE_NR);
	if (listener < 0) {
		perror("seccomp listener");
		return 30;
	}

	child = fork();
	if (child < 0)
		return 31;
	if (child == 0) {
		long ret = raw_syscall0(FOREIGN_BSD_WRITE_NR);
		_exit(ret == SECCOMP_MAGIC_RESULT ? 0 : 40);
	}

	{
		struct pollfd pfd = { .fd = listener, .events = POLLIN };
		int ready = poll(&pfd, 1, 2000);

		if (ready <= 0) {
			kill(child, SIGKILL);
			waitpid(child, &status, 0);
			close(listener);
			return 32;
		}
	}
	memset(&request, 0, sizeof(request));
	if (ioctl(listener, SECCOMP_IOCTL_NOTIF_RECV, &request) != 0) {
		perror("SECCOMP_IOCTL_NOTIF_RECV");
		kill(child, SIGKILL);
		waitpid(child, &status, 0);
		close(listener);
		return 32;
	}
	if (request.data.nr != FOREIGN_BSD_WRITE_NR || (pid_t)request.pid != child)
		return 33;

	memset(&response, 0, sizeof(response));
	response.id = request.id;
	response.val = SECCOMP_MAGIC_RESULT;
	if (ioctl(listener, SECCOMP_IOCTL_NOTIF_SEND, &response) != 0) {
		perror("SECCOMP_IOCTL_NOTIF_SEND");
		return 34;
	}
	if (waitpid(child, &status, 0) != child)
		return 35;
	close(listener);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return 36;
	printf("SECCOMP_USER_NOTIF_PASS nr=0x%lx supervised_result=0x%x\n",
	       (unsigned long)request.data.nr, SECCOMP_MAGIC_RESULT);
	return 0;
}

int main(int argc, char **argv)
{
	int rc;

	if (argc == 2 && strcmp(argv[1], "--sud-only") == 0)
		return test_syscall_user_dispatch();
	if (argc != 1) {
		fprintf(stderr, "usage: %s [--sud-only]\n", argv[0]);
		return 2;
	}

	rc = test_syscall_user_dispatch();
	if (rc != 0)
		return rc;
	rc = test_seccomp_user_notification();
	if (rc != 0)
		return rc;
	puts("X86_MEDIATION_ENABLERS_PASS");
	return 0;
}

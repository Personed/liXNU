// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>

#include "../../fki-ko/fki_x86_64_darwin_syscall.h"

static const struct fki_x86_darwin_syscall_regs bsd_write = {
	.rax = 0x02000004,
	.rdi = 0x100000001,
	.rsi = 0x200000002,
	.rdx = 0x300000003,
	.r10 = 0x400000004,
	.r8 = 0x500000005,
	.r9 = 0x600000006,
	.rflags = FKI_X86_RFLAGS_FIXED | FKI_X86_RFLAGS_IF | FKI_X86_RFLAGS_ZF,
};

static void test_decode(void)
{
	const struct {
		fki_u64 rax;
		enum fki_x86_darwin_syscall_class class;
		fki_u32 number;
	} cases[] = {
		{ 0x0100001f, FKI_X86_DARWIN_SYSCALL_MACH, 31 },
		{ 0x02000004, FKI_X86_DARWIN_SYSCALL_BSD, 4 },
		{ 0x02000000, FKI_X86_DARWIN_SYSCALL_BSD, 0 },
		{ 0x03000003, FKI_X86_DARWIN_SYSCALL_MDEP, 3 },
		{ 0x04ffffff, FKI_X86_DARWIN_SYSCALL_DIAG, 0xffffff },
	};
	const fki_u64 invalid[] = {
		39, 0x40000027, 0x05000001, 0xff000001,
		0x102000004ULL, 0xffffffffffffffe1ULL,
	};
	struct fki_x86_darwin_syscall_regs regs = bsd_write;
	struct fki_x86_darwin_syscall call;
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		regs.rax = cases[i].rax;
		assert(fki_x86_darwin_syscall_decode(&regs, &call) == 0);
		assert(call.class == cases[i].class);
		assert(call.number == cases[i].number);
		assert(call.args[0] == regs.rdi && call.args[1] == regs.rsi);
		assert(call.args[2] == regs.rdx && call.args[3] == regs.r10);
		assert(call.args[4] == regs.r8 && call.args[5] == regs.r9);
	}
	for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		regs.rax = invalid[i];
		assert(fki_x86_darwin_syscall_decode(&regs, &call) == -EOPNOTSUPP);
		assert(call.class == FKI_X86_DARWIN_SYSCALL_DIAG);
		assert(call.number == 0xffffff && call.args[3] == regs.r10);
	}
	assert(fki_x86_darwin_syscall_decode(NULL, &call) == -EINVAL);
	assert(fki_x86_darwin_syscall_decode(&regs, NULL) == -EINVAL);
}

static void test_bsd_success(void)
{
	const struct {
		enum fki_x86_darwin_bsd_return_type type;
		fki_u64 primary, secondary;
		fki_u64 rax, rdx;
	} cases[] = {
		{ FKI_X86_DARWIN_BSD_RET_NONE, 7, 8, 0x02000004, 0x300000003 },
		{ FKI_X86_DARWIN_BSD_RET_INT_PAIR, 0xffffffff, 0x80000000,
		  0xffffffffffffffffULL, 0xffffffff80000000ULL },
		{ FKI_X86_DARWIN_BSD_RET_UINT_PAIR, 0xffffffff, 0x80000000,
		  0xffffffff, 0x80000000 },
		{ FKI_X86_DARWIN_BSD_RET_U64, 0x123456789abcdef0ULL, 8,
		  0x123456789abcdef0ULL, 0 },
	};
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		struct fki_x86_darwin_syscall_regs regs = bsd_write;

		regs.rflags |= FKI_X86_RFLAGS_CF;
		assert(fki_x86_darwin_bsd_complete(&regs, cases[i].type,
						  cases[i].primary,
						  cases[i].secondary, 0) == 0);
		assert(regs.rax == cases[i].rax && regs.rdx == cases[i].rdx);
		assert(regs.rflags == bsd_write.rflags);
		assert(regs.rdi == bsd_write.rdi && regs.rsi == bsd_write.rsi);
		assert(regs.r10 == bsd_write.r10 && regs.r8 == bsd_write.r8);
		assert(regs.r9 == bsd_write.r9);
	}
}

static void test_bsd_error_and_rejected_results(void)
{
	struct fki_x86_darwin_syscall_regs regs = bsd_write;
	enum fki_x86_darwin_bsd_return_type type = FKI_X86_DARWIN_BSD_RET_U64;

	/* Darwin EFAULT is a positive errno. Error preserves the saved RDX. */
	assert(fki_x86_darwin_bsd_complete(&regs, type, 7, 8, 14) == 0);
	assert(regs.rax == 14 && regs.rdx == bsd_write.rdx);
	assert(regs.rflags == (bsd_write.rflags | FKI_X86_RFLAGS_CF));

	regs = bsd_write;
	assert(fki_x86_darwin_bsd_complete(&regs, type, 7, 8, -1) == -EINVAL);
	assert(fki_x86_darwin_bsd_complete(&regs, type, 7, 8, -2) == -EINVAL);
	assert(fki_x86_darwin_bsd_complete(&regs, 99, 7, 8, 0) == -EINVAL);
	assert(regs.rax == bsd_write.rax && regs.rdx == bsd_write.rdx);
	assert(regs.rflags == bsd_write.rflags);

	regs.rax = 0x0100001f;
	assert(fki_x86_darwin_bsd_complete(&regs, type, 7, 8, 0) == -EOPNOTSUPP);
	assert(regs.rax == 0x0100001f && regs.rdx == bsd_write.rdx);
	assert(regs.rflags == bsd_write.rflags);
	assert(fki_x86_darwin_bsd_complete(NULL, type, 7, 8, 0) == -EINVAL);
}

int main(void)
{
	test_decode();
	test_bsd_success();
	test_bsd_error_and_rejected_results();
	puts("X86_DARWIN_SYSCALL_REGISTERS_PASS");
	return 0;
}

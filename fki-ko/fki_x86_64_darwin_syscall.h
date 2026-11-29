/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include "fki_x86_64_context.h"

/* Private register helpers for an already-attributed Darwin x86_64 stop. */
#define FKI_X86_DARWIN_SYSCALL_CLASS_SHIFT 24U
#define FKI_X86_DARWIN_SYSCALL_NUMBER_MASK 0x00ffffffU

enum fki_x86_darwin_syscall_class {
	FKI_X86_DARWIN_SYSCALL_MACH = 1,
	FKI_X86_DARWIN_SYSCALL_BSD = 2,
	FKI_X86_DARWIN_SYSCALL_MDEP = 3,
	FKI_X86_DARWIN_SYSCALL_DIAG = 4,
};

struct fki_x86_darwin_syscall_regs {
	fki_u64 rax, rdi, rsi, rdx, r10, r8, r9, rflags;
};

struct fki_x86_darwin_syscall {
	enum fki_x86_darwin_syscall_class class;
	fki_u32 number;
	fki_u64 args[6];
};

/*
 * The pinned XNU entry recognizes classes 1 through 4. Its header reserves
 * class 5 for Mach IPC, but the x86_64 entry rejects it. Require canonical
 * zero-extended encodings from the Darwin wrappers. The low 24 bits of a
 * Mach call carry the positive trap magnitude.
 */
static inline int fki_x86_darwin_syscall_decode(
	const struct fki_x86_darwin_syscall_regs *regs,
	struct fki_x86_darwin_syscall *call)
{
	fki_u64 class;

	if (!regs || !call)
		return -EINVAL;
	class = regs->rax >> FKI_X86_DARWIN_SYSCALL_CLASS_SHIFT;
	if (class < FKI_X86_DARWIN_SYSCALL_MACH ||
	    class > FKI_X86_DARWIN_SYSCALL_DIAG)
		return -EOPNOTSUPP;

	*call = (struct fki_x86_darwin_syscall) {
		.class = class,
		.number = regs->rax & FKI_X86_DARWIN_SYSCALL_NUMBER_MASK,
		.args = { regs->rdi, regs->rsi, regs->rdx, regs->r10,
			  regs->r8, regs->r9 },
	};
	return 0;
}

enum fki_x86_darwin_bsd_return_type {
	FKI_X86_DARWIN_BSD_RET_NONE,
	FKI_X86_DARWIN_BSD_RET_INT_PAIR,
	FKI_X86_DARWIN_BSD_RET_UINT_PAIR,
	FKI_X86_DARWIN_BSD_RET_U64,
};

static inline fki_u64 fki_x86_darwin_bsd_sign_extend(fki_u32 word)
{
	if (word & 0x80000000U)
		return 0xffffffff00000000ULL | word;
	return word;
}

/*
 * Encode a completed BSD syscall. The caller owns the saved stop and maps
 * the syscall-table return type to this register format. Negative XNU
 * control results (ERESTART, EJUSTRETURN) need separate continuation logic.
 */
static inline int fki_x86_darwin_bsd_complete(
	struct fki_x86_darwin_syscall_regs *regs,
	enum fki_x86_darwin_bsd_return_type type,
	fki_u64 primary, fki_u64 secondary, int darwin_errno)
{
	if (!regs || darwin_errno < 0)
		return -EINVAL;
	if (regs->rax >> FKI_X86_DARWIN_SYSCALL_CLASS_SHIFT !=
	    FKI_X86_DARWIN_SYSCALL_BSD)
		return -EOPNOTSUPP;

	if (darwin_errno) {
		regs->rax = darwin_errno;
		regs->rflags |= FKI_X86_RFLAGS_CF;
		return 0;
	}

	switch (type) {
	case FKI_X86_DARWIN_BSD_RET_NONE:
		break;
	case FKI_X86_DARWIN_BSD_RET_INT_PAIR:
		regs->rax = fki_x86_darwin_bsd_sign_extend(primary);
		regs->rdx = fki_x86_darwin_bsd_sign_extend(secondary);
		break;
	case FKI_X86_DARWIN_BSD_RET_UINT_PAIR:
		regs->rax = (fki_u32)primary;
		regs->rdx = (fki_u32)secondary;
		break;
	case FKI_X86_DARWIN_BSD_RET_U64:
		regs->rax = primary;
		regs->rdx = 0;
		break;
	default:
		return -EINVAL;
	}
	regs->rflags &= ~FKI_X86_RFLAGS_CF;
	return 0;
}

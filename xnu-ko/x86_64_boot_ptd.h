/* SPDX-License-Identifier: APSL-2.0 */
#pragma once

#include "x86_64_boot_args.h"

#define XNU_X86_BOOT_PTD_ENTRIES 2048U
#define XNU_X86_BOOT_PTD_LEAF_BYTES (1ULL << 21)

/*
 * Build a test fixture for a bounded, 2 MiB identity-mapped interval below
 * 4 GiB. This is not the BootPTD used by XNU: the pinned XNU profile builds
 * an identity map covering 0 through 4 GiB. The fixture maps only the
 * caller-supplied interval and must never be passed to XNU or installed as a
 * kernel page-table root.
 *
 * The caller supplies a contiguous, owned, 2 MiB-aligned interval and a
 * private fixture table. Start and length must be exact multiples of 2 MiB;
 * page zero is excluded. The builder leaves the table unchanged on error.
 */
int xnu_x86_boot_ptd_build(xnu_boot_u64 *entries, unsigned int count,
			   xnu_boot_u64 owned_pa, xnu_boot_u64 owned_bytes);

/* SPDX-License-Identifier: APSL-2.0 */
#pragma once

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stddef.h>
#endif

/*
 * Check the public XNU 26.5 i386 boot_args envelope. The caller owns the
 * read-only host view and must keep the full span accessible during the call.
 * The result is returned in the register ABI and no embedded address is used.
 */
int xnu_x86_cooperative_read_boot_args(const void *view, size_t extent);

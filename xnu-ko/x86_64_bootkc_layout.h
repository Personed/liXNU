/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include <linux/types.h>

#define XNU_X86_BOOTKC_NKPT 500U
#define XNU_X86_BOOTKC_APERTURE_BYTES \
	((u64)XNU_X86_BOOTKC_NKPT * 512 * 4096)

int xnu_x86_bootkc_validate_layout(u64 base, u64 bytes);

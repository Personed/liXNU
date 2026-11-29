/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include <linux/sizes.h>
#include <linux/types.h>

#define BOOTKC_IMAGE_BYTES 0x4078000UL
#define BOOTKC_IMAGE_OFFSET SZ_1M
#define BOOTKC_RESERVATION_ALIGN SZ_2M

int bootkc_validate_pinned_layout(u64 base, u64 bytes);
int test_stage_bootkc_digest(void *memory, u64 base, u64 bytes, bool *written,
			     const char *expected_sha256);
int test_stage_bootkc(void *memory, u64 base, u64 bytes, bool *written);

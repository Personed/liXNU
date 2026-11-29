/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <linux/types.h>
#include <linux/sizes.h>
#define BOOTKC_IMAGE_BYTES 0x4078000ULL
#define BOOTKC_IMAGE_OFFSET SZ_1M
int test_stage_bootkc_manifest(void *memory, u64 base, u64 bytes, bool *written,
				       const char *expected_sha256);

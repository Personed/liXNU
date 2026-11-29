/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include "bootkc_stage.h"

int test_stage_bootkc_manifest(void *memory, u64 base, u64 bytes, bool *written,
			       const char *expected_sha256, u32 *entry_count);

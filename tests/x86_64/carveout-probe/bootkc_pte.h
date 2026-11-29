/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include <linux/types.h>

int bootkc_pte_validate_placement(u64 base, u64 bytes, u64 generation);
int test_validate_bootkc_ptes(void *memory, u64 base, u64 bytes,
			      u64 generation, const char *expected_sha256,
			      bool fail_after_write);

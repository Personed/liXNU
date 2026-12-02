/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include "fki.h"

/* Validate only source-pinned boot metadata inside an already-owned FKI lease. */
int fki_lease_boot_handoff_preflight(const struct fki_region *region);

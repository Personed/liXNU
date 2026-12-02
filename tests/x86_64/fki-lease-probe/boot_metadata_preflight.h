/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once

#include "fki.h"

/* Validate BootArgs/layout/EFI metadata plus a bounded lease-only PTD fixture. */
int fki_lease_boot_metadata_preflight(const struct fki_region *region);

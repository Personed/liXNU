// SPDX-License-Identifier: APSL-2.0
#include <errno.h>
#include "boot.h"
#include "x86_64_cooperative_boot_reader.h"

#if !defined(__x86_64__) || __SIZEOF_POINTER__ != 8
#error "The XNU boot reader requires the x86_64 LP64 ABI"
#endif

int xnu_x86_cooperative_read_boot_args(const void *view, size_t extent)
{
	const boot_args *args;

	if (!view || extent != sizeof(boot_args) ||
	    (uintptr_t)view % _Alignof(boot_args))
		return -EINVAL;
	args = view;
	if (args->Version != kBootArgsVersion ||
	    args->Revision > kBootArgsRevision1)
		return -EOPNOTSUPP;
	return 0;
}

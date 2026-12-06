// SPDX-License-Identifier: APSL-2.0
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>
#include "boot.h"
#include "../../xnu-ko/x86_64_cooperative_boot_reader.h"

int main(void)
{
	const long page_size = sysconf(_SC_PAGESIZE);
	unsigned char *pages;
	boot_args *args;

	assert(page_size >= (long)sizeof(*args));
	pages = mmap(NULL, 2 * (size_t)page_size, PROT_NONE,
		     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	assert(pages != MAP_FAILED);
	assert(mprotect(pages, page_size, PROT_READ | PROT_WRITE) == 0);
	args = (boot_args *)(pages + page_size - sizeof(*args));

	assert(xnu_x86_cooperative_read_boot_args(NULL, sizeof(*args)) == -EINVAL);
	assert(xnu_x86_cooperative_read_boot_args(pages + page_size,
						 sizeof(*args) - 1) == -EINVAL);
	assert(xnu_x86_cooperative_read_boot_args(pages + page_size,
						 sizeof(*args) + 1) == -EINVAL);
	assert(xnu_x86_cooperative_read_boot_args((unsigned char *)args + 1,
						 sizeof(*args)) == -EINVAL);

	args->Version = kBootArgsVersion;
	args->Revision = kBootArgsRevision1 + 1;
	assert(xnu_x86_cooperative_read_boot_args(args, sizeof(*args)) == -EOPNOTSUPP);
	args->Revision = kBootArgsRevision0;
	args->Version = kBootArgsVersion1;
	assert(xnu_x86_cooperative_read_boot_args(args, sizeof(*args)) == -EOPNOTSUPP);

	args->Version = kBootArgsVersion;
	/* Embedded addresses are outside the reader's contract. */
	args->KC_hdrs_vaddr = (uintptr_t)(pages + page_size);
	args->MemoryMap = 1;
	assert(mprotect(pages, page_size, PROT_READ) == 0);
	assert(xnu_x86_cooperative_read_boot_args(args, sizeof(*args)) == 0);

	assert(mprotect(pages, page_size, PROT_READ | PROT_WRITE) == 0);
	args->Revision = kBootArgsRevision1;
	assert(mprotect(pages, page_size, PROT_READ) == 0);
	assert(xnu_x86_cooperative_read_boot_args(args, sizeof(*args)) == 0);
	assert(munmap(pages, 2 * (size_t)page_size) == 0);
	return 0;
}

/* SPDX-License-Identifier: APSL-2.0 */
#include <assert.h>
#include <errno.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x86_64_boot_args.h"

/* Userspace adapters for the pinned platform code. */
typedef uintptr_t vm_offset_t;
typedef size_t vm_size_t;
#define __APPLE_API_PRIVATE 1
#define CONFIG_SPTM 0
#define SECURITY_READ_ONLY_LATE(type) type
#define kalloc_type(type, flags) calloc(1, sizeof(type))
#define kfree_type(type, pointer) free(pointer)

static jmp_buf handle_panic;
static const char *expected_panic;

static void __attribute__((noreturn))
panic(const char *format, ...)
{
	if (expected_panic) {
		assert(strncmp(format, expected_panic, strlen(expected_panic)) == 0);
		longjmp(handle_panic, 1);
	}
	fputs("unexpected panic in pinned ADT reader\n", stderr);
	abort();
}

static bool
os_add3_overflow(uintptr_t first, uintptr_t second, uintptr_t third, uintptr_t *out)
{
	uintptr_t partial;

	return __builtin_add_overflow(first, second, &partial) ||
	       __builtin_add_overflow(partial, third, out);
}

#include "device-tree.pinned.h"
/* The pinned parser has signed loop counters in an unrelated search path. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "device-tree.pinned.inc"
#pragma GCC diagnostic pop

#define SHA512_DIGEST_LENGTH 64
#define cc_clear(size, data) memset(data, 0, size)
#define cc_memcpy(destination, source, size) memcpy(destination, source, size)
#define assert3u(actual, operator, expected) assert((actual) operator (expected))

static unsigned int cpuid_calls;

#ifndef XNU_LINUX_HOSTED_PMAP
/* Force the native feature checks to skip hardware entropy instructions. */
#define CPUID_LEAF7_FEATURE_RDSEED (1U << 18)
#define CPUID_FEATURE_RDRAND (1ULL << 62)
#define cpu_pause() ((void)0)

static uint64_t
cpuid_leaf7_features(void)
{
	cpuid_calls++;
	return 0;
}

static uint64_t
cpuid_features(void)
{
	cpuid_calls++;
	return 0;
}
#endif

#include "boot-seed.pinned.inc"

int
main(void)
{
	_Alignas(4) unsigned char tree[XNU_X86_HOSTED_SEED_ADT_BYTES];
	unsigned char seed[XNU_X86_HOSTED_SEED_BYTES] = { 0 };
	unsigned char received[XNU_X86_HOSTED_SEED_BYTES];
	unsigned char supplemental[3 * SEED_SIZE];
	DTEntry chosen;
	const void *value;
	unsigned int size;
	const unsigned char *stored;

	assert(xnu_x86_boot_device_tree_build_seed(tree, sizeof(tree), seed, sizeof(seed)) == -EINVAL);
	for (size_t i = 0; i < sizeof(seed); i++) {
		seed[i] = (unsigned char)(i ^ 0x5a);
	}
	assert(xnu_x86_boot_device_tree_build_seed(tree, sizeof(tree) - 1, seed, sizeof(seed)) == -EINVAL);
	assert(xnu_x86_boot_device_tree_build_seed(tree, sizeof(tree), seed, sizeof(seed) - 1) == -EINVAL);
	assert(xnu_x86_boot_device_tree_build_seed(tree, sizeof(tree), seed, sizeof(seed)) == 0);

	SecureDTInit(tree, sizeof(tree));
	assert(SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess);
	assert(SecureDTGetProperty(chosen, "random-seed", &value, &size) == kSuccess);
	assert(size == sizeof(seed) && memcmp(value, seed, size) == 0);
	stored = value;

	bootseed_init_bootloader(BOOTLOADER_ENTROPY_REQUEST_SIZE, received);
	assert(memcmp(received, seed, BOOTLOADER_ENTROPY_REQUEST_SIZE) == 0);
	for (size_t i = 0; i < BOOTLOADER_ENTROPY_REQUEST_SIZE; i++) {
		assert(stored[i] == 0);
	}
	memset(supplemental, 0xa5, sizeof(supplemental));
	bootseed_init_native(sizeof(supplemental), supplemental);
#ifdef XNU_LINUX_HOSTED_PMAP
	_Static_assert(BOOTLOADER_ENTROPY_REQUEST_SIZE == XNU_X86_HOSTED_SEED_BYTES,
	    "hosted profile draws all four seed blocks from the ADT");
	assert(cpuid_calls == 0);
	for (size_t i = 0; i < sizeof(supplemental); i++) {
		assert(supplemental[i] == 0);
	}
#else
	_Static_assert(BOOTLOADER_ENTROPY_REQUEST_SIZE == 64, "native efiboot seed size");
	assert(cpuid_calls == 2);
	assert(memcmp(stored + 64, seed + 64, sizeof(seed) - 64) == 0);
#endif

	expected_panic = "Expected ";
	if (setjmp(handle_panic) == 0) {
		bootseed_init_bootloader(BOOTLOADER_ENTROPY_REQUEST_SIZE, received);
		abort();
	}
	puts("pinned XNU boot seed profile passed");
	return 0;
}

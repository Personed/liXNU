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
#define cc_clear(size, data) clear_seed_buffer(size, data, __builtin_object_size(data, 0))
#define cc_memcpy(destination, source, size) memcpy(destination, source, size)
#define assert3u(actual, operator, expected) assert((actual) operator (expected))

static unsigned char mixer_inputs[3][2 * SHA512_DIGEST_LENGTH];
static size_t mixer_calls;
static size_t cleanup_sizes[3];
static size_t cleanup_calls;

static void
clear_seed_buffer(size_t size, void *data, size_t capacity)
{
	assert(size <= capacity);
	if (mixer_calls == sizeof(mixer_inputs) / sizeof(mixer_inputs[0])) {
		assert(cleanup_calls < sizeof(cleanup_sizes) / sizeof(cleanup_sizes[0]));
		assert(size == capacity);
		cleanup_sizes[cleanup_calls++] = size;
	}
	memset(data, 0, size);
}

static unsigned int cpuid_calls;

/* Observe the actual mixer inputs without executing the crypto library. */
struct ccdigest_info {
	size_t block_size;
};

static const struct ccdigest_info ccsha512_ltc_di = { .block_size = 128 };

static void
cchmac(const struct ccdigest_info *info, size_t key_size, const void *key,
    size_t input_size, const void *input, void *output)
{
	assert(info == &ccsha512_ltc_di);
	assert(key_size == SHA512_DIGEST_LENGTH && key != NULL);
	assert(mixer_calls < sizeof(mixer_inputs) / sizeof(mixer_inputs[0]));
	assert(input_size == sizeof(mixer_inputs[0]));
	memcpy(mixer_inputs[mixer_calls++], input, input_size);
	memset(output, 0xa5, SHA512_DIGEST_LENGTH);
}

#ifndef XNU_LINUX_HOSTED_PMAP
/* Use the native RDRAND path with an emulated instruction. */
#define CPUID_LEAF7_FEATURE_RDSEED (1U << 18)
#define CPUID_FEATURE_RDRAND (1ULL << 62)
#define cpu_pause() ((void)0)

static const uint64_t rdrand_first = UINT64_C(0x0123456789abcdef);
static size_t rdrand_calls;

static uint64_t
test_rdrand(void)
{
	return rdrand_first + rdrand_calls++;
}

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
	return CPUID_FEATURE_RDRAND;
}
#endif

#include "boot-seed.pinned.inc"

int
main(void)
{
	_Alignas(4) unsigned char tree[XNU_X86_HOSTED_SEED_ADT_BYTES];
	unsigned char seed[XNU_X86_HOSTED_SEED_BYTES] = { 0 };
	unsigned char received[XNU_X86_HOSTED_SEED_BYTES];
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

#ifdef XNU_LINUX_HOSTED_PMAP
	_Static_assert(BOOTLOADER_ENTROPY_REQUEST_SIZE == XNU_X86_HOSTED_SEED_BYTES,
	    "hosted profile draws all four seed blocks from the ADT");
#else
	_Static_assert(BOOTLOADER_ENTROPY_REQUEST_SIZE == 64, "native efiboot seed size");
#endif
	bootseed_init();
	assert(memcmp(kprngseed, seed, SEED_SIZE) == 0);
	assert(mixer_calls == 3);
	assert(cleanup_calls == 3);
	assert(cleanup_sizes[0] == 2 * SEED_SIZE);
	assert(cleanup_sizes[1] == 4 * SEED_SIZE);
	assert(cleanup_sizes[2] == 3 * SEED_SIZE);
#ifdef XNU_LINUX_HOSTED_PMAP
	assert(cpuid_calls == 0);
	for (size_t i = 0; i < mixer_calls; i++) {
		assert(memcmp(mixer_inputs[i], &seed[(i + 1) * SEED_SIZE], SEED_SIZE) == 0);
		for (size_t j = SEED_SIZE; j < sizeof(mixer_inputs[i]); j++) {
			assert(mixer_inputs[i][j] == 0);
		}
	}
#else
	const unsigned char zero_block[SEED_SIZE] = { 0 };
	const size_t samples_per_block = SEED_SIZE / sizeof(rdrand_first);

	assert(cpuid_calls == 2);
	assert(rdrand_calls == 3 * samples_per_block * 512);
	for (size_t i = 0; i < mixer_calls; i++) {
		assert(memcmp(mixer_inputs[i], zero_block, SEED_SIZE) == 0);
		for (size_t j = 0; j < samples_per_block; j++) {
			uint64_t sample = rdrand_first + (i * samples_per_block + j) * 512;
			size_t offset = SEED_SIZE + j * sizeof(sample);

			assert(memcmp(&mixer_inputs[i][offset], &sample, sizeof(sample)) == 0);
		}
	}
	assert(memcmp(stored + SEED_SIZE, seed + SEED_SIZE, sizeof(seed) - SEED_SIZE) == 0);
#endif
	for (size_t i = 0; i < BOOTLOADER_ENTROPY_REQUEST_SIZE; i++) {
		assert(stored[i] == 0);
	}

	expected_panic = "Expected ";
	if (setjmp(handle_panic) == 0) {
		bootseed_init_bootloader(BOOTLOADER_ENTROPY_REQUEST_SIZE, received);
		abort();
	}
	puts("pinned XNU boot seed profile passed");
	return 0;
}

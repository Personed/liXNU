// SPDX-License-Identifier: GPL-2.0-only
/* Validate the synthetic boot layout before copying the verified image. */
#include <crypto/sha2.h>
#include <linux/errno.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "bootkc_stage.h"
#include "x86_64_boot_layout.h"

static int hex_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

static bool sha256_hex_matches(const u8 digest[32], const char *text)
{
	int i, high, low;

	if (!text || strlen(text) != 64)
		return false;
	for (i = 0; i < 32; i++) {
		high = hex_value(text[i * 2]);
		low = hex_value(text[i * 2 + 1]);
		if (high < 0 || low < 0 || digest[i] != ((high << 4) | low))
			return false;
	}
	return !text[64];
}

int bootkc_validate_pinned_layout(u64 base, u64 bytes)
{
	struct xnu_x86_boot_args *args;
	const struct xnu_x86_boot_layout layout = {
		.carveout_pa = base, .carveout_size = bytes, .boot_args_pa = base,
		.bootstrap_bytes = 0x203000, .hib_bytes = SZ_1M,
		.idle_kernel_pt_pages = 500,
	};
	int err;

	if (bytes != SZ_128M || !base || !IS_ALIGNED(base, BOOTKC_RESERVATION_ALIGN) ||
	    base > U32_MAX - 2 * SZ_1M)
		return -EINVAL;
	args = kzalloc(sizeof(*args), GFP_KERNEL);
	if (!args)
		return -ENOMEM;
	args->Version = 2;
	args->Revision = 1;
	args->efiMode = 64;
	args->kaddr = base + BOOTKC_IMAGE_OFFSET;
	args->ksize = BOOTKC_IMAGE_BYTES;
	args->kslide = base;
	args->KC_hdrs_vaddr = base + 2 * SZ_1M;
	args->MemoryMap = base + SZ_4K;
	args->MemoryMapSize = sizeof(struct xnu_x86_efi_memory_range);
	args->MemoryMapDescriptorSize = sizeof(struct xnu_x86_efi_memory_range);
	args->deviceTreeP = base + 2 * SZ_4K;
	args->deviceTreeLength = 48;
	args->PhysicalMemorySize = bytes;
	err = xnu_x86_boot_layout_validate(args, &layout);
	kfree(args);
	return err;
}

int test_stage_bootkc_digest(void *memory, u64 base, u64 bytes, bool *written,
				     const char *expected_sha256)
{
	const struct firmware *firmware;
	u8 digest[32];
	u8 *image = (u8 *)memory + BOOTKC_IMAGE_OFFSET;
	unsigned long test_offset = BOOTKC_IMAGE_BYTES / 2;
	unsigned long i;
	int err;

	err = bootkc_validate_pinned_layout(base, bytes);
	if (err)
		return err;
	err = request_firmware_direct(&firmware, "lixnu/staged-bootkc.bin", NULL);
	if (err)
		return err;
	if (firmware->size != BOOTKC_IMAGE_BYTES) {
		err = -EINVAL;
		goto out;
	}
	if (expected_sha256) {
		sha256(firmware->data, firmware->size, digest);
		if (!sha256_hex_matches(digest, expected_sha256)) {
			err = -EINVAL;
			goto out;
		}
	}
	*written = true;
	for (i = 0; i < BOOTKC_IMAGE_BYTES; i++)
		image[i] = firmware->data[i] ^ 0xff;
	memcpy(image, firmware->data, BOOTKC_IMAGE_BYTES - 1);
	if (!memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES)) {
		err = -EIO;
		goto out;
	}
	image[BOOTKC_IMAGE_BYTES - 1] = firmware->data[BOOTKC_IMAGE_BYTES - 1];
	if (memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES)) {
		err = -EIO;
		goto out;
	}
	image[test_offset] ^= 1;
	if (!memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES)) {
		err = -EIO;
		goto out;
	}
	image[test_offset] ^= 1;
	if (memcmp(image, firmware->data, BOOTKC_IMAGE_BYTES))
		err = -EIO;
out:
	release_firmware(firmware);
	return err;
}

int test_stage_bootkc(void *memory, u64 base, u64 bytes, bool *written)
{
	return test_stage_bootkc_digest(memory, base, bytes, written, NULL);
}

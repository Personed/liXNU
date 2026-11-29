// SPDX-License-Identifier: GPL-2.0-only
/* Validate the synthetic boot layout before copying the verified image. */
#include <crypto/sha2.h>
#include <linux/errno.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "bootkc_stage.h"
#include "x86_64_bootkc_layout.h"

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
	return xnu_x86_bootkc_validate_layout(base, bytes);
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

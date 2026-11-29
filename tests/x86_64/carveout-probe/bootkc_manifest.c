// SPDX-License-Identifier: GPL-2.0-only
/* Test-only firmware+manifest BootKC placement staging. */
#include <crypto/sha2.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "bootkc_manifest.h"
#include "x86_64_boot_layout.h"

#define MANIFEST_HEADER_SIZE 128ULL
#define MANIFEST_ENTRY_SIZE 32ULL
#define MANIFEST_VERSION 1
#define MANIFEST_LAYOUT_VERSION 1
#define MANIFEST_PLAN_VERSION 1
#define MANIFEST_COPY 1
#define MANIFEST_ZERO_FILL 2
#define MANIFEST_MAX_ENTRIES 64

static u64 manifest_u64(const u8 *p)
{
	u64 value;
	memcpy(&value, p, sizeof(value));
	return value;
}

static u32 manifest_u32(const u8 *p)
{
	u32 value;
	memcpy(&value, p, sizeof(value));
	return value;
}

static bool bootkc_ranges_overlap(u64 a, u64 alen, u64 b, u64 blen)
{
	return a < b + blen && b < a + alen;
}

static bool position_copied(const u8 *entries, u32 count, u64 position)
{
	u32 i;

	for (i = 0; i < count; i++) {
		const u8 *entry = entries + i * MANIFEST_ENTRY_SIZE;
		u64 destination = manifest_u64(entry + 8);
		u64 length = manifest_u64(entry + 16);

		if (manifest_u32(entry) == MANIFEST_COPY && position >= destination &&
		    position - destination < length)
			return true;
	}
	return false;
}

static int validate_layout(u64 base, u64 bytes)
{
	struct xnu_x86_boot_args *args;
	const struct xnu_x86_boot_layout layout = {
		.carveout_pa = base, .carveout_size = bytes, .boot_args_pa = base,
		.bootstrap_bytes = 0x203000, .hib_bytes = SZ_1M,
		.idle_kernel_pt_pages = 500,
	};
	int err;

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

	if (!text)
		return false;
	for (i = 0; i < 32; i++) {
		high = hex_value(text[i * 2]);
		low = hex_value(text[i * 2 + 1]);
		if (high < 0 || low < 0 || digest[i] != ((high << 4) | low))
			return false;
	}
	return !text[64];
}

int test_stage_bootkc_manifest(void *memory, u64 base, u64 bytes, bool *written,
				       const char *expected_sha256)
{
	const struct firmware *source = NULL, *manifest = NULL;
	const u8 *entries, *collection;
	u8 digest[32], manifest_digest[32], *image;
	u64 source_size, reservation_size, reservation_align;
	u64 image_offset, image_size, outer, kernel, fixups;
	u32 count, version, header_size, entry_size, layout_version, plan_version;
	u32 i, j;
	int err = -EINVAL;

	if (bytes != SZ_128M)
		return -EINVAL;
	err = validate_layout(base, bytes);
	if (err)
		return err;
	err = request_firmware_direct(&source, "lixnu/bootkc-collection.bin", NULL);
	if (err)
		return err;
	err = request_firmware_direct(&manifest, "lixnu/bootkc-manifest.bin", NULL);
	if (err)
		goto out;
	err = -EINVAL;
	if (manifest->size < MANIFEST_HEADER_SIZE)
		goto out;
	if (memcmp(manifest->data, "LIXNUBM1", 8))
		goto out;
	version = manifest_u32(manifest->data + 8);
	header_size = manifest_u32(manifest->data + 12);
	entry_size = manifest_u32(manifest->data + 16);
	count = manifest_u32(manifest->data + 20);
	if (version != MANIFEST_VERSION || header_size != MANIFEST_HEADER_SIZE ||
	    entry_size != MANIFEST_ENTRY_SIZE || !count || count > MANIFEST_MAX_ENTRIES ||
	    manifest->size != MANIFEST_HEADER_SIZE + (u64)count * MANIFEST_ENTRY_SIZE)
		goto out;

	source_size = manifest_u64(manifest->data + 24);
	reservation_size = manifest_u64(manifest->data + 32);
	reservation_align = manifest_u64(manifest->data + 40);
	image_offset = manifest_u64(manifest->data + 48);
	image_size = manifest_u64(manifest->data + 56);
	layout_version = manifest_u32(manifest->data + 96);
	plan_version = manifest_u32(manifest->data + 100);
	outer = manifest_u64(manifest->data + 104);
	kernel = manifest_u64(manifest->data + 112);
	fixups = manifest_u64(manifest->data + 120);
	if (layout_version != MANIFEST_LAYOUT_VERSION || plan_version != MANIFEST_PLAN_VERSION ||
	    source_size != source->size || source_size > UINT_MAX ||
	    reservation_size != bytes || reservation_align != SZ_2M ||
	    image_offset != BOOTKC_IMAGE_OFFSET || image_size != BOOTKC_IMAGE_BYTES ||
	    image_offset > bytes || image_size > bytes - image_offset)
		goto out;
	sha256(source->data, source->size, digest);
	if (memcmp(digest, manifest->data + 64, 32))
		goto out;

	entries = manifest->data + MANIFEST_HEADER_SIZE;
	collection = source->data;
	for (i = 0; i < count; i++) {
		const u8 *entry = entries + i * MANIFEST_ENTRY_SIZE;
		u32 type = manifest_u32(entry);
		u32 flags = manifest_u32(entry + 4);
		u64 destination = manifest_u64(entry + 8);
		u64 length = manifest_u64(entry + 16);
		u64 source_offset = manifest_u64(entry + 24);

		if ((type != MANIFEST_COPY && type != MANIFEST_ZERO_FILL) || flags || !length ||
		    destination >= image_size || length > image_size - destination)
			goto out;
		if (type == MANIFEST_COPY) {
			if (source_offset >= source_size || length > source_size - source_offset)
				goto out;
		} else if (source_offset) {
			goto out;
		}
	}
	for (i = 0; i < count; i++) {
		const u8 *entry = entries + i * MANIFEST_ENTRY_SIZE;
		u64 destination = manifest_u64(entry + 8);
		u64 length = manifest_u64(entry + 16);
		u64 source_offset = manifest_u64(entry + 24);

		for (j = i + 1; j < count; j++) {
			const u8 *other = entries + j * MANIFEST_ENTRY_SIZE;
			u64 other_destination = manifest_u64(other + 8);
			u64 other_length = manifest_u64(other + 16);
			u64 other_source = manifest_u64(other + 24);

			if (bootkc_ranges_overlap(destination, length, other_destination, other_length))
				goto out;
			if (manifest_u32(entry) == MANIFEST_COPY && manifest_u32(other) == MANIFEST_COPY &&
			    bootkc_ranges_overlap(source_offset, length, other_source, other_length))
				goto out;
		}
	}
	if (!position_copied(entries, count, outer) || !position_copied(entries, count, kernel) ||
	    !position_copied(entries, count, fixups))
		goto out;

	sha256(manifest->data, manifest->size, manifest_digest);
	if (!sha256_hex_matches(manifest_digest, expected_sha256))
		goto out;

	image = memory + image_offset;
	*written = true;
	memset(image, 0xa5, image_size);
	for (i = 0; i < count; i++) {
		const u8 *entry = entries + i * MANIFEST_ENTRY_SIZE;
		u64 destination = manifest_u64(entry + 8);
		u64 length = manifest_u64(entry + 16);
		u64 source_offset = manifest_u64(entry + 24);
		u64 byte;

		if (manifest_u32(entry) == MANIFEST_COPY) {
			for (byte = 0; byte < length; byte++)
				image[destination + byte] = collection[source_offset + byte] ^ 0xff;
		}
	}
	for (i = 0; i < count; i++) {
		const u8 *entry = entries + i * MANIFEST_ENTRY_SIZE;
		u64 destination = manifest_u64(entry + 8);
		u64 length = manifest_u64(entry + 16);
		u64 source_offset = manifest_u64(entry + 24);

		if (manifest_u32(entry) == MANIFEST_COPY) {
			memcpy(image + destination, collection + source_offset, length - 1);
			if (!memcmp(image + destination, collection + source_offset, length))
				goto io_error;
			image[destination + length - 1] = collection[source_offset + length - 1];
		} else {
			memset(image + destination, 0, length);
		}
	}
	for (i = 0; i < count; i++) {
		const u8 *entry = entries + i * MANIFEST_ENTRY_SIZE;
		u64 destination = manifest_u64(entry + 8);
		u64 length = manifest_u64(entry + 16);
		u64 source_offset = manifest_u64(entry + 24);

		if (manifest_u32(entry) == MANIFEST_COPY) {
			if (memcmp(image + destination, collection + source_offset, length) ||
			    !collection[source_offset + length - 1])
				goto io_error;
		} else if (memchr_inv(image + destination, 0, length)) {
			goto io_error;
		}
	}
	for (i = 0; i < count; i++) {
		const u8 *entry = entries + i * MANIFEST_ENTRY_SIZE;
		u64 destination = manifest_u64(entry + 8);
		u64 length = manifest_u64(entry + 16);
		u64 source_offset = manifest_u64(entry + 24);

		if (manifest_u32(entry) != MANIFEST_COPY)
			continue;
		image[destination] ^= 1;
		if (!memcmp(image + destination, collection + source_offset, length))
			goto io_error;
		image[destination] ^= 1;
		if (memcmp(image + destination, collection + source_offset, length))
			goto io_error;
		break;
	}
	pr_info("LIXNU_BOOTKC staged base=%#llx entries=%u image_bytes=%llu copy=matched zero_fill=matched positions=matched end_markers=matched omission=detected corruption=detected\n",
		(unsigned long long)base, count, (unsigned long long)image_size);
	err = 0;
	goto out;
io_error:
	err = -EIO;
out:
	if (manifest)
		release_firmware(manifest);
	release_firmware(source);
	return err;
}

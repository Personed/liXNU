/* SPDX-License-Identifier: APSL-2.0 */
#pragma once

#include "macho_parse_x86_64.h"
#include "x86_64_boot_layout.h"
#include "x86_64_page_table_audit.h"

/*
 * Check the initial high aliases needed by the pinned XNU's primary
 * fileset handoff. The caller supplies metadata inspected from the same
 * collection, including the unslid VM address of its outer __TEXT
 * containing the header. This profile accepts KC_hdrs_vaddr as a low
 * physical address and outer-only chained-fixup metadata.
 *
 * The outer and kernel headers must be supervisor-writable and the fixup
 * blob supervisor-readable in the supplied snapshot. This checks their
 * placement only. The caller must establish matching snapshot bytes, full
 * page-table ownership, segment/kext staging and fixup state separately.
 */
int xnu_x86_boot_kc_validate(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr);

/*
 * Inspect all outer segments directly from collection and compare each staged
 * file-backed span and zero-fill with the supplied image at args->kaddr.
 * The caller supplies private scratch storage and must keep all buffers stable
 * for the full check and through any later use. Source, image and scratch
 * must have independent backing, and scratch must also be disjoint from args.
 * The overlap check compares virtual ranges and cannot detect aliased backing.
 * This checks bytes
 * before rebasing, not source authenticity, unmapped image gaps, page-table
 * mappings, fixup semantics or readiness to execute XNU.
 */
int xnu_x86_boot_kc_verify_staged(
	const struct xnu_x86_boot_args *args,
	const void *collection, unsigned long collection_size,
	const void *image, unsigned long image_size,
	struct xnu_macho_x86_64_segment *scratch, unsigned int capacity);

struct xnu_x86_boot_kc_local_reloc_audit {
	xnu_boot_u32 relocation_count;
	xnu_boot_u32 width32_count;
	xnu_boot_u32 width64_count;
	/* The relocation table does not overlap the outer chained-fixups blob. */
	xnu_boot_u32 table_disjoint_from_chain_metadata;
	/* Set only after all outer format-11 chain words were walked, or none exist. */
	xnu_boot_u32 chained_target_disjointness_verified;
};

struct xnu_x86_boot_kc_local_reloc_target {
	xnu_boot_u64 file_offset;
	xnu_boot_u64 staged_offset;
	xnu_boot_u32 width;
};

/*
 * Read-only preflight of outer LC_DYSYMTAB local relocations against a
 * separately staged, still-unslid image. Before calling, the caller must run
 * xnu_x86_boot_kc_verify_staged() against the same immutable collection and
 * image; that check establishes unique segment ownership for the file and
 * staged spans used below. Validate the 32/64-bit store encoding, signed
 * r_address displacement from the first writable outer segment, file-backed
 * targets and unchanged source/staged target bytes. The first writable base
 * need not equal BootArgs.kaddr. The caller must bind metadata, segments and
 * image to the same immutable collection and keep all buffers disjoint and
 * stable. Scratch must hold one target record per local relocation and may be
 * reordered. External, PC-relative, symbolic or unsupported relocation
 * encodings are rejected. When outer chained fixups are present, it walks
 * their outer format-11 words and proves target-word disjointness. This never
 * applies a relocation or enters XNU.
 */
int xnu_x86_boot_kc_preflight_local_relocations(
	const struct xnu_x86_boot_args *args,
	const struct xnu_macho_x86_64_info *fileset,
	const struct xnu_macho_x86_64_segment *outer_segments,
	unsigned int outer_segment_count,
	const void *collection, unsigned long collection_size,
	const void *staged_image, unsigned long staged_image_size,
	struct xnu_x86_boot_kc_local_reloc_target *target_scratch,
	unsigned int target_capacity,
	struct xnu_x86_boot_kc_local_reloc_audit *audit);

/*
 * Reparse fileset metadata and the outer segment list from the supplied
 * collection, verify the full staged image, preflight every supported local
 * relocation, and then add kslide to each 32/64-bit vanilla target in place.
 * Every target and addition is checked before the first write, so any reported
 * validation error leaves staged_image unchanged. Fileset metadata and both
 * scratch buffers may be updated/reordered. The caller must keep the collection
 * immutable and provide a writable, stable staged image throughout the
 * operation. This does not apply chained fixups or enter XNU.
 */
int xnu_x86_boot_kc_apply_local_relocations(
	const struct xnu_x86_boot_args *args,
	struct xnu_macho_x86_64_info *fileset,
	struct xnu_macho_x86_64_segment *segment_scratch,
	unsigned int segment_capacity,
	const void *collection, unsigned long collection_size,
	void *staged_image, unsigned long staged_image_size,
	struct xnu_x86_boot_kc_local_reloc_target *target_scratch,
	unsigned int target_capacity,
	struct xnu_x86_boot_kc_local_reloc_audit *audit);

/*
 * Prepare a separate revision-1 candidate from revision-0 core fields and
 * validate the header/fixup mappings above. Caller must supply distinct,
 * input/output objects that are disjoint from each other and all other input
 * objects; revision-1-only input fields must be
 * zero. On a validation failure after copying,
 * the candidate is zeroed; argument failures before copying leave it untouched.
 * A successful candidate is still not bootable without the remaining checks.
 */
int xnu_x86_boot_kc_prepare(
	struct xnu_x86_boot_args *out,
	const struct xnu_x86_boot_args *base,
	xnu_boot_u64 header_pa, xnu_boot_u64 slide,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr);

/*
 * Validate the outer LC_UNIXTHREAD entry against all outer segment records
 * and the supplied page-table snapshot. The caller must provide the complete
 * outer segment list, bind it and fileset metadata to the same immutable
 * collection, and establish that
 * the staged bytes match it. The entry's first byte must lie in one executable
 * file-backed segment and map through a supervisor-executable alias.
 * Further instruction bytes and all other entry requirements need their own
 * validation before a transition.
 */
#define XNU_X86_BOOT_KC_MAX_OUTER_SEGMENTS 1024U
int xnu_x86_boot_kc_validate_entry(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr,
	const struct xnu_macho_x86_64_segment *outer_segments,
	unsigned int outer_segment_count,
	xnu_boot_u64 collection_bytes);

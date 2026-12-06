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
 * Require one exact __TEXT segment containing the full staged header.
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

/* Also require zero bytes before, between and after the outer segments.
 * This variant may reorder the entries in the private scratch buffer. */
int xnu_x86_boot_kc_verify_staged_image(
	const struct xnu_x86_boot_args *args,
	const void *collection, unsigned long collection_size,
	const void *image, unsigned long image_size,
	struct xnu_macho_x86_64_segment *scratch, unsigned int capacity);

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

/* Validate a nonempty window from RIP, including all pages and the entire
 * file-backed executable segment extent. Any overlapping segment is rejected.
 * The caller still binds the segment list, source and staged bytes to the same
 * immutable collection and validates the remaining execution/return state. */
int xnu_x86_boot_kc_validate_entry_span(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr,
	const struct xnu_macho_x86_64_segment *outer_segments,
	unsigned int outer_segment_count,
	xnu_boot_u64 collection_bytes, xnu_boot_u64 span_bytes);

/* Check a caller-supplied format-11 primary rebase target and its requested
 * access span against the complete outer segment list and a stable snapshot.
 * The caller must first validate the BootKC placement against the same args,
 * layout and snapshot, verify that the word belongs to a bounded chain, bind
 * all metadata and bytes to the same immutable image, audit the complete root
 * and preserve it until use. Segment protection semantics, actual fixup writes,
 * CPU state, entry and recovery are separate requirements. */
int xnu_x86_boot_kc_validate_primary_target(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_segment *segments,
	unsigned int segment_count, xnu_boot_u64 collection_bytes,
	xnu_boot_u64 encoded_word, xnu_boot_u64 access_bytes,
	unsigned int permissions);

#define XNU_X86_BOOT_KC_MAX_CHAIN_PAGES 1000000ULL
#define XNU_X86_BOOT_KC_MAX_CHAIN_WORDS 1000000ULL
/* Validate format-11 primary chains and supervisor-writable fixup words and
 * readable target bytes. The caller binds fileset metadata, all segments and
 * source bytes to the same immutable collection; verifies staged bytes and
 * full page-table ownership; and retains all inputs until use. This bounded
 * read-only preflight neither applies fixups nor establishes entry/recovery. */
/* The counted variant writes validated_words only after complete success;
 * when supplied, it must point to separate writable storage, not an input. */
int xnu_x86_boot_kc_validate_primary_chains_count(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr,
	const struct xnu_macho_x86_64_segment *segments, unsigned int segment_count,
	const void *collection, unsigned long collection_bytes,
	xnu_boot_u64 *validated_words);
int xnu_x86_boot_kc_validate_primary_chains(
	const struct xnu_x86_boot_args *args,
	const struct xnu_x86_boot_layout *layout,
	const struct xnu_x86_page_table_snapshot *snapshot,
	const struct xnu_macho_x86_64_info *fileset,
	xnu_boot_u64 outer_text_vmaddr,
	const struct xnu_macho_x86_64_segment *segments, unsigned int segment_count,
	const void *collection, unsigned long collection_bytes);

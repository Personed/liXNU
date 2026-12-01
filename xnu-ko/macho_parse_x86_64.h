/* SPDX-License-Identifier: APSL-2.0 */
#pragma once

/*
 * Parse-only x86_64 Mach-O reader. This API deliberately has no loader,
 * allocator, rebase, or XNU entry operation. Values match the public XNU
 * headers pinned at xnu-12377.121.6.
 */
typedef unsigned int xnu_macho_u32;
typedef unsigned short xnu_macho_u16;
typedef unsigned long long xnu_macho_u64;

#define XNU_MACHO_X86_64_PARSE_EINVAL 22
#define XNU_MACHO_X86_64_PARSE_ENOEXEC 8
#define XNU_MACHO_X86_64_PARSE_EOPNOTSUPP 95

/* Bounded plan keeps the in-kernel result object below a 2 KiB stack frame. */
#define XNU_MACHO_X86_64_MAX_SEGMENTS 24U

#define XNU_MACHO_X86_64_THREAD_STATE_ABSENT 0U
#define XNU_MACHO_X86_64_THREAD_STATE_VALID 1U
#define XNU_MACHO_X86_64_THREAD_STATE_UNSUPPORTED 2U
#define XNU_MACHO_X86_64_THREAD_STATE_MALFORMED 3U
#define XNU_MACHO_X86_64_THREAD_STATE_DUPLICATE 4U

#define XNU_MACHO_X86_64_HAS_SYMTAB (1U << 0)
#define XNU_MACHO_X86_64_HAS_DYLD_INFO (1U << 1)
#define XNU_MACHO_X86_64_HAS_CHAINED_FIXUPS (1U << 2)
#define XNU_MACHO_X86_64_HAS_UNINTERPRETED_LINKEDIT (1U << 3)
#define XNU_MACHO_X86_64_HAS_UNCLASSIFIED_COMMANDS (1U << 4)
#define XNU_MACHO_X86_64_IS_FILESET (1U << 5)
#define XNU_MACHO_X86_64_HAS_KERNEL_ENTRY (1U << 6)
/* The kernel's first load command is LC_SEGMENT_64. */
#define XNU_MACHO_X86_64_KERNEL_FIRST_CMD_SEGMENT (1U << 7)

struct xnu_macho_x86_64_segment {
	unsigned char name[16];
	xnu_macho_u64 vmaddr;
	xnu_macho_u64 vmsize;
	xnu_macho_u64 fileoff;
	xnu_macho_u64 filesize;
	xnu_macho_u32 maxprot;
	xnu_macho_u32 initprot;
	xnu_macho_u32 flags;
	xnu_macho_u32 section_count;
	/* Zero when no chained-starts record describes this segment. */
	xnu_macho_u32 chained_pointer_format;
	xnu_macho_u16 chained_page_size;
	xnu_macho_u16 chained_page_count;
};

/* File offsets are relative to the complete collection. */
struct xnu_macho_x86_64_fixup_extent {
	xnu_macho_u64 linkedit_vmaddr;
	xnu_macho_u64 linkedit_vmsize;
	xnu_macho_u64 linkedit_fileoff;
	xnu_macho_u64 linkedit_filesize;
	xnu_macho_u32 dataoff;
	xnu_macho_u32 datasize; /* Zero when the command is absent. */
};

/* Outer LC_DYSYMTAB local relocation table, when present. */
struct xnu_macho_x86_64_local_reloc_extent {
	xnu_macho_u64 linkedit_vmaddr;
	xnu_macho_u64 linkedit_vmsize;
	xnu_macho_u64 linkedit_fileoff;
	xnu_macho_u64 linkedit_filesize;
	xnu_macho_u32 dataoff;
	xnu_macho_u32 count;
	xnu_macho_u32 command_present;
};

struct xnu_macho_x86_64_info {
	xnu_macho_u64 vm_low;
	xnu_macho_u64 vm_high;
	xnu_macho_u64 entry;
	xnu_macho_u32 segment_count;
	/* Nonzero mapped segments; excludes the __PAGEZERO reservation. */
	xnu_macho_u32 mapped_segment_count;
	/* Metadata only: success never means the image is loadable or fixups work. */
	xnu_macho_u32 inspection_flags;
	xnu_macho_u32 unclassified_load_command_count;
	xnu_macho_u32 linkedit_data_command_count;
	/* Counts from dyld_chained_starts_in_image, zero without that command. */
	xnu_macho_u32 chained_starts_segment_count;
	xnu_macho_u32 chained_starts_nonempty_segment_count;
	/* Root header identity and nested fileset metadata; never a load plan. */
	xnu_macho_u32 file_type;
	xnu_macho_u32 cpu_subtype;
	xnu_macho_u32 load_command_count;
	xnu_macho_u32 load_command_bytes;
	xnu_macho_u32 fileset_entry_count;
	xnu_macho_u32 kernel_entry_filetype;
	xnu_macho_u32 kernel_entry_cpusubtype;
	xnu_macho_u32 kernel_entry_ncmds;
	xnu_macho_u32 kernel_entry_sizeofcmds;
	/* Optional LC_UNIXTHREAD metadata; unsupported states do not reject a fileset. */
	xnu_macho_u32 fileset_thread_state64_status;
	xnu_macho_u32 kernel_entry_thread_state64_status;
	xnu_macho_u32 kernel_entry_segment_count;
	xnu_macho_u64 kernel_entry_vmaddr;
	xnu_macho_u64 kernel_entry_fileoff;
	xnu_macho_u64 fileset_thread_rip;
	xnu_macho_u64 kernel_entry_thread_rip;
	struct xnu_macho_x86_64_fixup_extent fileset_fixups;
	struct xnu_macho_x86_64_fixup_extent kernel_entry_fixups;
	struct xnu_macho_x86_64_local_reloc_extent fileset_local_relocs;
	/* Filesets index this array with kernel_entry_segment_count only. */
	struct xnu_macho_x86_64_segment segments[XNU_MACHO_X86_64_MAX_SEGMENTS];
};

/*
 * Return 0 for the metadata inspection subset, including bounded framing of
 * the outer MH_FILESET header and load commands and of one embedded
 * com.apple.kernel header and load commands. Embedded kernel segment extents
 * are checked against the complete collection. The outer __LINKEDIT extent
 * is checked when the outer header declares chained fixups or a nonempty
 * local-relocation table. A unique outer LC_DYSYMTAB is recorded; nonempty
 * local relocation records must fit within the unique outer __LINKEDIT and
 * external relocation records are rejected. Record encodings and targets are
 * not interpreted by this parser. Each chained-fixups command, if present,
 * must fit within the file and VM ranges
 * of its own header's unique __LINKEDIT.
 * Outer and embedded LC_UNIXTHREAD state is reported as optional metadata;
 * unsupported, malformed or duplicate states do not reject a fileset.
 * Fileset fixup bytes, section payloads and file/member ownership are not
 * validated. segment_count and mapped_segment_count stay zero for filesets.
 * Return -EOPNOTSUPP for a required command, ABI, segment count, page size, or
 * pointer format outside that subset and -ENOEXEC for malformed input. The
 * output contains at most XNU_MACHO_X86_64_MAX_SEGMENTS descriptors in Mach-O
 * command order. Chained-
 * fixup headers and starts tables are structurally validated and summarized,
 * never interpreted or applied. For nonzero import counts, a nonempty symbols
 * pool after the header is required and the import table extent is checked;
 * individual import name offsets and string contents are not validated.
 * Dyld page-count prefixes are preserved; x86_64 MULTI/LAST starts are
 * unsupported. Nonzero max_valid_pointer values must agree across nonempty
 * starts records. The sole segment-count exception accepts one zero-VM
 * segment immediately before a final __LINKEDIT only when its starts slot is
 * empty. A file-backed CTF exception requires a zero-VM SG_NORELOC segment
 * with read-only protections and one bounded (__CTF,__ctf) section; it is not
 * included in mapped VM counts.
 * Dyld-info extents are only bounds-checked and flagged. Unknown optional
 * commands are counted. Callers must not infer loader/fixup support from
 * success. On every failure with a non-NULL output pointer, zero the complete
 * output.
 */
int xnu_macho_x86_64_parse(const void *file, unsigned long file_size,
			   struct xnu_macho_x86_64_info *out);

#ifndef __KERNEL__
/*
 * Inspect the standalone XNU __HIB,__text entry variant in userspace.
 * Report its file offset and remaining file-backed section bytes after finding
 * exactly one file-backed __text
 * section marked S_ATTR_PURE_INSTRUCTIONS under a read-write __HIB segment.
 * The entry file offset must be at or beyond the end of the load commands. The
 * first byte after the commands is accepted.
 * The regular parser still requires an executable segment. Results describe
 * artifact metadata only.
 */
int xnu_macho_x86_64_inspect_hib_entry(const void *file, unsigned long file_size,
				     struct xnu_macho_x86_64_info *out,
				     xnu_macho_u64 *entry_fileoff,
				     xnu_macho_u64 *section_bytes_remaining);

#endif

/*
 * Report outer fileset segment extents in Mach-O command order using
 * caller-owned storage. Bounds framing, segment ranges and section counts;
 * section contents and entry/fixup semantics require separate validation.
 * On error the reported count is zero and segment contents are unspecified.
 */
int xnu_macho_x86_64_inspect_outer_segments(const void *file,
					    unsigned long file_size,
					    struct xnu_macho_x86_64_segment *segments,
					    unsigned int capacity, unsigned int *count);

/* Userspace-only fileset audit; no implementation or declaration in xnu.ko. */
#ifndef __KERNEL__
/*
 * Optional, read-only audit for every member of a pinned fileset. This is
 * deliberately separate from the generic parser and does not change its
 * acceptance rules or result layout. A successful audit means each member's
 * complete header and load-command table is file-backed by exactly one outer
 * segment at the same VM/file delta. It checks the command sizes XNU consumes
 * for LC_SEGMENT_64 section arrays and LC_SYMTAB, then checks the selected
 * nlist_64 span when XNU has both a symbol table and __LINKEDIT segment. The
 * last matching command is selected, matching the pinned XNU implementation.
 * It does not validate symbol contents, string tables, fixups, segment
 * protections, loader eligibility, or execution. Overlapping nlist spans are
 * counted pairwise up to the bounded overlap tracker capacity; they are not
 * rejected by themselves. The completeness flag distinguishes a full count
 * from a lower bound. On error, partial counts and the first rejected
 * member's ordinal, location, failure stage, and parser result are retained
 * when available.
 */
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE 0U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_INVALID_ARGUMENT 1U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_OUTER_HEADER 2U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NOT_FILESET 3U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_OUTER_SEGMENTS 4U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_ENTRY_COMMAND 5U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_HEADER 6U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_COMMANDS 7U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_BACKING 8U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_ENTRY_COUNT 9U
#define XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_SYMBOLS 10U
struct xnu_macho_x86_64_fileset_member_audit {
	xnu_macho_u32 fileset_entry_count;
	xnu_macho_u32 audited_member_count;
	xnu_macho_u32 backed_member_count;
	xnu_macho_u32 external_file_backed_segment_count;
	xnu_macho_u32 member_with_symtab_count;
	xnu_macho_u32 member_with_linkedit_count;
	xnu_macho_u32 member_with_nonempty_nlist_count;
	xnu_macho_u64 duplicate_symtab_command_count;
	xnu_macho_u64 duplicate_linkedit_segment_count;
	xnu_macho_u64 nlist_span_count;
	xnu_macho_u64 nlist_entry_count;
	xnu_macho_u64 nlist_byte_count;
	xnu_macho_u64 nlist_span_overlap_pair_count;
	/* False only when the bounded overlap tracker reached its capacity. */
	xnu_macho_u32 nlist_span_overlap_analysis_complete;
	int failure_result;
	xnu_macho_u32 failure_stage;
	/* One-based LC_FILESET_ENTRY ordinal; zero when no member was rejected. */
	xnu_macho_u32 failed_member_ordinal;
	xnu_macho_u32 failed_member_location_valid;
	xnu_macho_u64 failed_member_fileoff;
	xnu_macho_u64 failed_member_vmaddr;
};

int xnu_macho_x86_64_audit_fileset_members(
	const void *file, unsigned long file_size,
	struct xnu_macho_x86_64_fileset_member_audit *out);
#endif /* !__KERNEL__ */

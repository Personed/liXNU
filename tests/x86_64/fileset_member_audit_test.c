// SPDX-License-Identifier: GPL-2.0-only
/* Synthetic fixtures for the optional strict fileset-member audit. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../xnu-ko/macho_parse_x86_64.h"

#define FILE_BYTES 16384U
#define HEADER_SIZE 32U
#define OUTER_SEGMENT_OFF HEADER_SIZE
#define OUTER_SEGMENT_SIZE 72U
#define FIRST_ENTRY_OFF (OUTER_SEGMENT_OFF + OUTER_SEGMENT_SIZE)
#define ENTRY_SIZE 56U
#define SECOND_ENTRY_OFF (FIRST_ENTRY_OFF + ENTRY_SIZE)
#define KERNEL_OFF 4096U
#define KEXT_OFF 8192U
#define SEGMENT_COMMAND_SIZE 72U
#define SYMTAB_COMMAND_SIZE 24U
#define MEMBER_COMMANDS_SIZE (SEGMENT_COMMAND_SIZE * 2U + SYMTAB_COMMAND_SIZE)
#define MEMBER_TEXT_COMMAND_OFF 0U
#define MEMBER_LINKEDIT_COMMAND_OFF SEGMENT_COMMAND_SIZE
#define MEMBER_SYMTAB_COMMAND_OFF (SEGMENT_COMMAND_SIZE * 2U)
#define LC_SEGMENT_64 0x19U
#define LC_SYMTAB 0x2U
#define LC_FILESET_ENTRY 0x80000035U
#define MH_MAGIC_64 0xfeedfacfU
#define MH_EXECUTE 2U
#define MH_KEXT_BUNDLE 11U
#define MH_FILESET 12U
#define CPU_TYPE_X86_64 0x01000007U
#define CPU_SUBTYPE_X86_64_ALL 3U
#define ANY_U64 (~0ULL)
#define NLIST_SPAN_TRACK_LIMIT 4096U
#define NLIST_SPAN_LIMIT_FIXTURE_MEMBERS (NLIST_SPAN_TRACK_LIMIT + 1U)
#define NLIST_SPAN_FIXTURE_STRIDE 0x1000U

static void put_u32(unsigned char *p, unsigned int value)
{
	p[0] = value & 0xffU;
	p[1] = (value >> 8) & 0xffU;
	p[2] = (value >> 16) & 0xffU;
	p[3] = (value >> 24) & 0xffU;
}

static void put_u64(unsigned char *p, unsigned long long value)
{
	put_u32(p, (unsigned int)value);
	put_u32(p + 4, (unsigned int)(value >> 32));
}

static void put_name(unsigned char *p, const char *name)
{
	unsigned int i;

	memset(p, 0, 16);
	for (i = 0; i < 16 && name[i]; i++)
		p[i] = (unsigned char)name[i];
}

static void write_segment(unsigned char *command, const char *name,
			  unsigned long long vmaddr,
			  unsigned long long vmsize,
			  unsigned long long fileoff,
			  unsigned long long filesize,
			  unsigned int protections)
{
	put_u32(command, LC_SEGMENT_64);
	put_u32(command + 4, SEGMENT_COMMAND_SIZE);
	put_name(command + 8, name);
	put_u64(command + 24, vmaddr);
	put_u64(command + 32, vmsize);
	put_u64(command + 40, fileoff);
	put_u64(command + 48, filesize);
	put_u32(command + 56, protections);
	put_u32(command + 60, protections);
	put_u32(command + 64, 0);
	put_u32(command + 68, 0);
}

static void write_symtab(unsigned char *command, unsigned int symoff,
			 unsigned int nsyms)
{
	put_u32(command, LC_SYMTAB);
	put_u32(command + 4, SYMTAB_COMMAND_SIZE);
	put_u32(command + 8, symoff);
	put_u32(command + 12, nsyms);
}

static void write_member(unsigned char *file, unsigned int fileoff,
			 unsigned int filetype, unsigned int symoff,
			 unsigned int nsyms)
{
	unsigned char *member = file + fileoff;
	unsigned char *commands = member + HEADER_SIZE;
	unsigned long long member_vmaddr = 0x100000ULL + fileoff;

	put_u32(member, MH_MAGIC_64);
	put_u32(member + 4, CPU_TYPE_X86_64);
	put_u32(member + 8, CPU_SUBTYPE_X86_64_ALL);
	put_u32(member + 12, filetype);
	put_u32(member + 16, 3);
	put_u32(member + 20, MEMBER_COMMANDS_SIZE);
	write_segment(commands + MEMBER_TEXT_COMMAND_OFF, "__TEXT",
		      member_vmaddr, 0x1000ULL, fileoff, 0x1000ULL, 5U);
	write_segment(commands + MEMBER_LINKEDIT_COMMAND_OFF, "__LINKEDIT",
		      0x103000ULL, 0x1000ULL, 0x3000ULL, 0x1000ULL, 1U);
	write_symtab(commands + MEMBER_SYMTAB_COMMAND_OFF, symoff, nsyms);
}

static void write_entry(unsigned char *file, unsigned int offset,
			const char *identifier, unsigned long long vmaddr,
			unsigned long long fileoff)
{
	unsigned char *entry = file + offset;

	put_u32(entry, LC_FILESET_ENTRY);
	put_u32(entry + 4, ENTRY_SIZE);
	put_u64(entry + 8, vmaddr);
	put_u64(entry + 16, fileoff);
	put_u32(entry + 24, 32U);
	put_u32(entry + 28, 0);
	memcpy(entry + 32, identifier, strlen(identifier) + 1U);
}

static void make_valid_fileset(unsigned char *file)
{
	unsigned char *segment = file + OUTER_SEGMENT_OFF;

	memset(file, 0, FILE_BYTES);
	put_u32(file, MH_MAGIC_64);
	put_u32(file + 4, CPU_TYPE_X86_64);
	put_u32(file + 8, CPU_SUBTYPE_X86_64_ALL);
	put_u32(file + 12, MH_FILESET);
	put_u32(file + 16, 3);
	put_u32(file + 20, OUTER_SEGMENT_SIZE + ENTRY_SIZE * 2U);
	write_segment(segment, "__TEXT", 0x100000ULL, FILE_BYTES, 0,
		      FILE_BYTES, 7U);
	write_entry(file, FIRST_ENTRY_OFF, "com.apple.kernel",
		    0x101000ULL, KERNEL_OFF);
	write_entry(file, SECOND_ENTRY_OFF, "com.apple.driver.test",
		    0x102000ULL, KEXT_OFF);
	write_member(file, KERNEL_OFF, MH_EXECUTE, 0x3100U, 2U);
	write_member(file, KEXT_OFF, MH_KEXT_BUNDLE, 0x3200U, 2U);
}

static int expect_result(const char *name, unsigned char *file, int expected,
			 int expect_generic_acceptance,
			 xnu_macho_u32 expected_stage,
			 xnu_macho_u32 expected_ordinal,
			 xnu_macho_u32 expected_audited,
			 xnu_macho_u32 expected_backed,
			 xnu_macho_u64 expected_spans,
			 xnu_macho_u64 expected_entries,
			 xnu_macho_u64 expected_bytes,
			 xnu_macho_u64 expected_overlaps,
			 xnu_macho_u64 expected_duplicate_symtabs,
			 xnu_macho_u64 expected_duplicate_linkedits)
{
	struct xnu_macho_x86_64_fileset_member_audit audit;
	struct xnu_macho_x86_64_info generic;
	int result;

	if (expect_generic_acceptance &&
	    xnu_macho_x86_64_parse(file, FILE_BYTES, &generic)) {
		fprintf(stderr, "FAIL: %s (generic parser rejected fixture)\n", name);
		return 1;
	}
	memset(&audit, 0xa5, sizeof(audit));
	result = xnu_macho_x86_64_audit_fileset_members(file, FILE_BYTES, &audit);
	if (result != expected || audit.failure_result != expected ||
	    audit.failure_stage != expected_stage ||
	    audit.failed_member_ordinal != expected_ordinal ||
	    audit.fileset_entry_count != (expected ? expected_ordinal : 2U) ||
	    audit.audited_member_count != expected_audited ||
	    audit.backed_member_count != expected_backed ||
	    audit.external_file_backed_segment_count != 1U ||
	    (expected_spans != ANY_U64 && audit.nlist_span_count != expected_spans) ||
	    (expected_entries != ANY_U64 && audit.nlist_entry_count != expected_entries) ||
	    (expected_bytes != ANY_U64 && audit.nlist_byte_count != expected_bytes) ||
	    (expected_overlaps != ANY_U64 &&
	     audit.nlist_span_overlap_pair_count != expected_overlaps) ||
	    (expected_duplicate_symtabs != ANY_U64 &&
	     audit.duplicate_symtab_command_count != expected_duplicate_symtabs) ||
	    (expected_duplicate_linkedits != ANY_U64 &&
	     audit.duplicate_linkedit_segment_count != expected_duplicate_linkedits)) {
		fprintf(stderr, "FAIL: %s (result=%d expected=%d entries=%u audited=%u backed=%u stage=%u member=%u spans=%llu entries_checked=%llu bytes=%llu overlaps=%llu)\n",
			name, result, expected, audit.fileset_entry_count,
			audit.audited_member_count, audit.backed_member_count,
			audit.failure_stage, audit.failed_member_ordinal,
			(unsigned long long)audit.nlist_span_count,
			(unsigned long long)audit.nlist_entry_count,
			(unsigned long long)audit.nlist_byte_count,
			(unsigned long long)audit.nlist_span_overlap_pair_count);
		return 1;
	}
	return 0;
}

static int expect_nlist_span_tracking_limit(void)
{
	const unsigned int member_count = NLIST_SPAN_LIMIT_FIXTURE_MEMBERS;
	const unsigned int entry_table_end =
		FIRST_ENTRY_OFF + ENTRY_SIZE * member_count;
	const unsigned int members_start =
		(entry_table_end + NLIST_SPAN_FIXTURE_STRIDE - 1U) &
		~(NLIST_SPAN_FIXTURE_STRIDE - 1U);
	const unsigned int members_bytes = NLIST_SPAN_FIXTURE_STRIDE * member_count;
	const unsigned int linkedit_fileoff = members_start + members_bytes;
	const unsigned int symoff = linkedit_fileoff + 0x100U;
	const unsigned int file_bytes = linkedit_fileoff + NLIST_SPAN_FIXTURE_STRIDE;
	const unsigned long long expected_overlap_pairs =
		((unsigned long long)NLIST_SPAN_TRACK_LIMIT *
		 (NLIST_SPAN_TRACK_LIMIT - 1U)) / 2U;
	struct xnu_macho_x86_64_fileset_member_audit audit;
	unsigned char *file = calloc(1, file_bytes);
	unsigned int i;
	int result;

	if (!file) {
		fprintf(stderr, "FAIL: unable to allocate nlist span limit fixture\n");
		return 1;
	}
	put_u32(file, MH_MAGIC_64);
	put_u32(file + 4, CPU_TYPE_X86_64);
	put_u32(file + 8, CPU_SUBTYPE_X86_64_ALL);
	put_u32(file + 12, MH_FILESET);
	put_u32(file + 16, 1U + member_count);
	put_u32(file + 20, OUTER_SEGMENT_SIZE + ENTRY_SIZE * member_count);
	write_segment(file + OUTER_SEGMENT_OFF, "__TEXT", 0x100000ULL,
		      file_bytes, 0, file_bytes, 7U);

	for (i = 0; i < member_count; i++) {
		unsigned int member_fileoff = members_start + i * NLIST_SPAN_FIXTURE_STRIDE;
		unsigned char *commands;
		char identifier[24];

		if (i == 0)
			memcpy(identifier, "com.apple.kernel", sizeof("com.apple.kernel"));
		else
			snprintf(identifier, sizeof(identifier), "com.apple.test%04u", i);
		write_entry(file, FIRST_ENTRY_OFF + i * ENTRY_SIZE, identifier,
			   0x100000ULL + member_fileoff, member_fileoff);
		write_member(file, member_fileoff, MH_KEXT_BUNDLE, symoff, 2U);
		commands = file + member_fileoff + HEADER_SIZE;
		put_u64(commands + MEMBER_LINKEDIT_COMMAND_OFF + 24U,
			0x100000ULL + linkedit_fileoff);
		put_u64(commands + MEMBER_LINKEDIT_COMMAND_OFF + 32U,
			NLIST_SPAN_FIXTURE_STRIDE);
		put_u64(commands + MEMBER_LINKEDIT_COMMAND_OFF + 40U,
			linkedit_fileoff);
		put_u64(commands + MEMBER_LINKEDIT_COMMAND_OFF + 48U,
			NLIST_SPAN_FIXTURE_STRIDE);
	}

	memset(&audit, 0, sizeof(audit));
	result = xnu_macho_x86_64_audit_fileset_members(file, file_bytes, &audit);
	free(file);
	if (result || audit.failure_result ||
	    audit.failure_stage != XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE ||
	    audit.fileset_entry_count != member_count ||
	    audit.audited_member_count != member_count ||
	    audit.backed_member_count != member_count ||
	    audit.member_with_symtab_count != member_count ||
	    audit.member_with_linkedit_count != member_count ||
	    audit.member_with_nonempty_nlist_count != member_count ||
	    audit.nlist_span_count != member_count ||
	    audit.nlist_entry_count != 2ULL * member_count ||
	    audit.nlist_byte_count != 32ULL * member_count ||
	    audit.nlist_span_overlap_pair_count != expected_overlap_pairs ||
	    audit.nlist_span_overlap_analysis_complete) {
		fprintf(stderr,
			"FAIL: 4097-span tracking boundary (result=%d entries=%llu spans=%llu nlists=%llu bytes=%llu overlaps=%llu complete=%u)\n",
			result, (unsigned long long)audit.fileset_entry_count,
			(unsigned long long)audit.nlist_span_count,
			(unsigned long long)audit.nlist_entry_count,
			(unsigned long long)audit.nlist_byte_count,
			(unsigned long long)audit.nlist_span_overlap_pair_count,
			audit.nlist_span_overlap_analysis_complete);
		return 1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	unsigned char file[FILE_BYTES];
	unsigned char *member, *commands;
	int failures = 0;
	FILE *output;

	if (argc > 4)
		return 2;

	make_valid_fileset(file);
	failures += expect_result(
		"valid members with shared outer linkedit and separate nlists", file,
		0, 0, XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE, 0, 2, 2,
		2, 4, 64, 0, 0, 0);

	make_valid_fileset(file);
	put_u64(file + SECOND_ENTRY_OFF + 8, 0x102001ULL);
	failures += expect_result(
		"member VM address has wrong file delta", file, -8, 1,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_BACKING,
		2, 2, 1, ANY_U64, ANY_U64, ANY_U64, ANY_U64, ANY_U64, ANY_U64);

	make_valid_fileset(file);
	put_u64(file + OUTER_SEGMENT_OFF + 48,
		KEXT_OFF + HEADER_SIZE + MEMBER_COMMANDS_SIZE - 1U);
	put_u32(file + KERNEL_OFF + HEADER_SIZE + MEMBER_SYMTAB_COMMAND_OFF + 12U,
		0U);
	put_u32(file + KEXT_OFF + HEADER_SIZE + MEMBER_SYMTAB_COMMAND_OFF + 12U,
		0U);
	failures += expect_result(
		"command table crosses into zero-fill", file, -8, 1,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_BACKING,
		2, 2, 1, ANY_U64, ANY_U64, ANY_U64, ANY_U64, ANY_U64, ANY_U64);

	make_valid_fileset(file);
	put_u32(file + KEXT_OFF + HEADER_SIZE + MEMBER_TEXT_COMMAND_OFF + 64U, 1U);
	failures += expect_result(
		"LC_SEGMENT_64 nsects exceeds cmdsize", file, -8, 1,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_COMMANDS,
		2, 1, 1, ANY_U64, ANY_U64, ANY_U64, ANY_U64, ANY_U64, ANY_U64);

	make_valid_fileset(file);
	put_u32(file + KEXT_OFF + HEADER_SIZE + MEMBER_SYMTAB_COMMAND_OFF + 4U, 16U);
	put_u32(file + KEXT_OFF + 20U, MEMBER_COMMANDS_SIZE - 8U);
	failures += expect_result(
		"LC_SYMTAB command is undersized", file, -8, 1,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_COMMANDS,
		2, 1, 1, ANY_U64, ANY_U64, ANY_U64, ANY_U64, ANY_U64, ANY_U64);

	make_valid_fileset(file);
	member = file + KERNEL_OFF;
	commands = member + HEADER_SIZE;
	put_u64(commands + MEMBER_LINKEDIT_COMMAND_OFF + 48U, 0x110ULL);
	failures += expect_result(
		"nlist crosses from file-backed data into zero-fill", file, -8, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_SYMBOLS,
		1, 1, 1, 0, 0, 0, ANY_U64, 0, 0);

	make_valid_fileset(file);
	commands = file + KERNEL_OFF + HEADER_SIZE;
	put_u32(commands + MEMBER_SYMTAB_COMMAND_OFF + 8U, 0x2fffU);
	failures += expect_result(
		"symoff precedes selected LINKEDIT", file, -8, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_SYMBOLS,
		1, 1, 1, 0, 0, 0, ANY_U64, 0, 0);

	make_valid_fileset(file);
	commands = file + KERNEL_OFF + HEADER_SIZE;
	put_u64(commands + MEMBER_LINKEDIT_COMMAND_OFF + 24U, 0x103001ULL);
	failures += expect_result(
		"nlist LINKEDIT delta lacks outer backing", file, -8, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_SYMBOLS,
		1, 1, 1, 0, 0, 0, ANY_U64, 0, 0);

	make_valid_fileset(file);
	commands = file + KERNEL_OFF + HEADER_SIZE;
	put_u32(commands + MEMBER_SYMTAB_COMMAND_OFF + 8U, 0x3fe0U);
	failures += expect_result(
		"nlist ends exactly at LINKEDIT and outer file limit", file, 0, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE, 0, 2, 2,
		2, 4, 64, 0, 0, 0);

	make_valid_fileset(file);
	member = file + KERNEL_OFF;
	commands = member + HEADER_SIZE;
	put_u32(member + 16U, 4U);
	put_u32(member + 20U, MEMBER_COMMANDS_SIZE + SYMTAB_COMMAND_SIZE);
	write_symtab(commands + MEMBER_SYMTAB_COMMAND_OFF, 0x2fffU, 1U);
	write_symtab(commands + MEMBER_COMMANDS_SIZE, 0x3180U, 2U);
	failures += expect_result(
		"last LC_SYMTAB is selected like XNU", file, 0, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE, 0, 2, 2,
		2, 4, 64, 0, 1, 0);

	make_valid_fileset(file);
	member = file + KERNEL_OFF;
	commands = member + HEADER_SIZE;
	put_u32(member + 16U, 4U);
	put_u32(member + 20U, MEMBER_COMMANDS_SIZE + SEGMENT_COMMAND_SIZE);
	put_u64(commands + MEMBER_LINKEDIT_COMMAND_OFF + 40U, 0x5000ULL);
	write_segment(commands + MEMBER_COMMANDS_SIZE, "__LINKEDIT",
		      0x103000ULL, 0x1000ULL, 0x3000ULL, 0x1000ULL, 1U);
	failures += expect_result(
		"last __LINKEDIT is selected like XNU", file, 0, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE, 0, 2, 2,
		2, 4, 64, 0, 0, 1);

	make_valid_fileset(file);
	put_u32(file + KERNEL_OFF + HEADER_SIZE + MEMBER_SYMTAB_COMMAND_OFF + 12U,
		0U);
	failures += expect_result(
		"zero symbols skip the nlist span", file, 0, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE, 0, 2, 2,
		1, 2, 32, 0, 0, 0);

	make_valid_fileset(file);
	member = file + KEXT_OFF;
	put_u32(member + 16U, 2U);
	put_u32(member + 20U, SEGMENT_COMMAND_SIZE * 2U);
	failures += expect_result(
		"member without LC_SYMTAB skips nlist audit", file, 0, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE, 0, 2, 2,
		1, 2, 32, 0, 0, 0);

	make_valid_fileset(file);
	put_u32(file + KEXT_OFF + HEADER_SIZE + MEMBER_SYMTAB_COMMAND_OFF + 8U,
		0x3100U);
	failures += expect_result(
		"actual overlapping nlist spans are counted but accepted", file, 0, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE, 0, 2, 2,
		2, 4, 64, 1, 0, 0);
	failures += expect_nlist_span_tracking_limit();

	if (failures)
		return 1;
	if (argc >= 2) {
		make_valid_fileset(file);
		output = fopen(argv[1], "wb");
		if (!output)
			return 2;
		if (fwrite(file, 1, sizeof(file), output) != sizeof(file)) {
			fclose(output);
			return 2;
		}
		if (fclose(output))
			return 2;
	}
	if (argc >= 3) {
		make_valid_fileset(file);
		put_u64(file + SECOND_ENTRY_OFF + 8, 0x102001ULL);
		output = fopen(argv[2], "wb");
		if (!output)
			return 2;
		if (fwrite(file, 1, sizeof(file), output) != sizeof(file)) {
			fclose(output);
			return 2;
		}
		if (fclose(output))
			return 2;
	}
	if (argc == 4) {
		make_valid_fileset(file);
		put_u32(file + KEXT_OFF + HEADER_SIZE + MEMBER_SYMTAB_COMMAND_OFF + 8U,
			0x2fffU);
		output = fopen(argv[3], "wb");
		if (!output)
			return 2;
		if (fwrite(file, 1, sizeof(file), output) != sizeof(file)) {
			fclose(output);
			return 2;
		}
		if (fclose(output))
			return 2;
	}
	puts("fileset member symbol backing audit fixtures passed");
	return 0;
}

// SPDX-License-Identifier: GPL-2.0-only
/* Synthetic fixtures for the optional strict fileset-member audit. */
#include <stdio.h>
#include <string.h>

#include "../../xnu-ko/macho_parse_x86_64.h"

#define FILE_BYTES 8192U
#define HEADER_SIZE 32U
#define OUTER_SEGMENT_OFF HEADER_SIZE
#define OUTER_SEGMENT_SIZE 72U
#define FIRST_ENTRY_OFF (OUTER_SEGMENT_OFF + OUTER_SEGMENT_SIZE)
#define ENTRY_SIZE 56U
#define SECOND_ENTRY_OFF (FIRST_ENTRY_OFF + ENTRY_SIZE)
#define KERNEL_OFF 4096U
#define KEXT_OFF 6144U
#define MEMBER_COMMANDS_SIZE (72U + 24U)
#define LC_SEGMENT_64 0x19U
#define LC_SYMTAB 0x2U
#define LC_FILESET_ENTRY 0x80000035U
#define MH_MAGIC_64 0xfeedfacfU
#define MH_EXECUTE 2U
#define MH_KEXT_BUNDLE 11U
#define MH_FILESET 12U
#define CPU_TYPE_X86_64 0x01000007U
#define CPU_SUBTYPE_X86_64_ALL 3U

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

static void write_member(unsigned char *file, unsigned int fileoff,
			 unsigned int filetype)
{
	unsigned char *member = file + fileoff;
	unsigned char *segment = member + HEADER_SIZE;
	unsigned char *symtab = segment + 72U;

	put_u32(member, MH_MAGIC_64);
	put_u32(member + 4, CPU_TYPE_X86_64);
	put_u32(member + 8, CPU_SUBTYPE_X86_64_ALL);
	put_u32(member + 12, filetype);
	put_u32(member + 16, 2);
	put_u32(member + 20, MEMBER_COMMANDS_SIZE);
	put_u32(segment, LC_SEGMENT_64);
	put_u32(segment + 4, 72U);
	put_name(segment + 8, "__TEXT");
	put_u32(segment + 64, 0);
	put_u32(symtab, LC_SYMTAB);
	put_u32(symtab + 4, 24U);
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
	put_u32(segment, LC_SEGMENT_64);
	put_u32(segment + 4, OUTER_SEGMENT_SIZE);
	put_name(segment + 8, "__TEXT");
	put_u64(segment + 24, 0x100000ULL);
	put_u64(segment + 32, FILE_BYTES);
	put_u64(segment + 40, 0);
	put_u64(segment + 48, FILE_BYTES);
	put_u32(segment + 56, 7);
	put_u32(segment + 60, 7);
	write_entry(file, FIRST_ENTRY_OFF, "com.apple.kernel",
		    0x101000ULL, KERNEL_OFF);
	write_entry(file, SECOND_ENTRY_OFF, "com.apple.driver.test",
		    0x101800ULL, KEXT_OFF);
	write_member(file, KERNEL_OFF, MH_EXECUTE);
	write_member(file, KEXT_OFF, MH_KEXT_BUNDLE);
}

static int expect_result(const char *name, unsigned char *file, int expected,
			 int expect_generic_acceptance, xnu_macho_u32 expected_stage,
			 xnu_macho_u32 expected_ordinal,
			 xnu_macho_u32 expected_audited,
			 xnu_macho_u32 expected_backed,
			 xnu_macho_u64 expected_fileoff,
			 xnu_macho_u64 expected_vmaddr)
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
	    audit.fileset_entry_count != 2U ||
	    audit.audited_member_count != expected_audited ||
	    audit.backed_member_count != expected_backed ||
	    audit.external_file_backed_segment_count != 1U ||
	    audit.failed_member_location_valid != (expected_ordinal ? 1U : 0U) ||
	    audit.failed_member_fileoff != expected_fileoff ||
	    audit.failed_member_vmaddr != expected_vmaddr) {
		fprintf(stderr, "FAIL: %s (result=%d expected=%d entries=%u audited=%u backed=%u stage=%u member=%u)\n",
			name, result, expected, audit.fileset_entry_count,
			audit.audited_member_count, audit.backed_member_count,
			audit.failure_stage, audit.failed_member_ordinal);
		return 1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	unsigned char file[FILE_BYTES];
	int failures = 0;
	FILE *output;

	if (argc > 3)
		return 2;

	make_valid_fileset(file);
	failures += expect_result(
		"valid kernel and kext backing", file, 0, 0,
		XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE, 0, 2, 2, 0, 0);

	make_valid_fileset(file);
	put_u64(file + SECOND_ENTRY_OFF + 8, 0x101801ULL);
	failures += expect_result("member VM address has wrong file delta", file,
				 -8, 1,
				 XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_BACKING,
				 2, 2, 1, KEXT_OFF, 0x101801ULL);

	make_valid_fileset(file);
	put_u64(file + OUTER_SEGMENT_OFF + 48,
		KEXT_OFF + HEADER_SIZE + MEMBER_COMMANDS_SIZE - 1U);
	failures += expect_result("command table crosses into zero-fill", file,
				 -8, 1,
				 XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_BACKING,
				 2, 2, 1, KEXT_OFF, 0x101800ULL);

	make_valid_fileset(file);
	put_u32(file + KEXT_OFF + HEADER_SIZE + 64U, 1U);
	failures += expect_result("LC_SEGMENT_64 nsects exceeds cmdsize", file,
				 -8, 1,
				 XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_COMMANDS,
				 2, 1, 1, KEXT_OFF, 0x101800ULL);

	make_valid_fileset(file);
	put_u32(file + KEXT_OFF + HEADER_SIZE + 72U + 4U, 16U);
	put_u32(file + KEXT_OFF + 20U, 72U + 16U);
	failures += expect_result("LC_SYMTAB command is undersized", file,
				 -8, 1,
				 XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_COMMANDS,
				 2, 1, 1, KEXT_OFF, 0x101800ULL);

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
	if (argc == 3) {
		make_valid_fileset(file);
		put_u64(file + SECOND_ENTRY_OFF + 8, 0x101801ULL);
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
	puts("fileset member backing audit fixtures passed");
	return 0;
}

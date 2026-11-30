// SPDX-License-Identifier: GPL-2.0-only
/* Read-only MH_FILESET metadata for the Intel Recovery audit. */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 /* expose O_NOFOLLOW in Darwin's fcntl.h */
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../../xnu-ko/macho_parse_x86_64.h"

#define MAX_COLLECTION_SIZE (1ULL << 30)
/* Userspace report, independent of the standalone parser's stack limit. */
#define MAX_OUTER_SEGMENTS 1024U

static void print_segment(const struct xnu_macho_x86_64_segment *segment,
			  int include_protections)
{
	unsigned int i;

	printf("{\"name_bytes_hex\":\"");
	for (i = 0; i < sizeof(segment->name); i++)
		printf("%02x", (unsigned int)segment->name[i]);
	printf("\",\"vmaddr\":\"0x%016" PRIx64 "\",\"vmsize\":\"0x%016" PRIx64 "\","
	       "\"fileoff\":\"0x%016" PRIx64 "\",\"filesize\":\"0x%016" PRIx64 "\","
	       "\"section_count\":%u",
	       (uint64_t)segment->vmaddr, (uint64_t)segment->vmsize,
	       (uint64_t)segment->fileoff, (uint64_t)segment->filesize,
	       segment->section_count);
	if (include_protections)
		printf(",\"maxprot\":%u,\"initprot\":%u,\"flags\":%u",
		       segment->maxprot, segment->initprot, segment->flags);
	putchar('}');
}

static void print_fixups(const struct xnu_macho_x86_64_fixup_extent *fixups)
{
	if (!fixups->datasize) {
		printf("null");
		return;
	}
	printf("{\"dataoff\":\"0x%016" PRIx64 "\",\"datasize\":\"0x%016" PRIx64 "\","
	       "\"linkedit_relative_offset\":\"0x%016" PRIx64 "\","
	       "\"linkedit\":{\"vmaddr\":\"0x%016" PRIx64 "\",\"vmsize\":\"0x%016" PRIx64 "\","
	       "\"fileoff\":\"0x%016" PRIx64 "\",\"filesize\":\"0x%016" PRIx64 "\"}}",
	       (uint64_t)fixups->dataoff, (uint64_t)fixups->datasize,
	       (uint64_t)(fixups->dataoff - fixups->linkedit_fileoff),
	       (uint64_t)fixups->linkedit_vmaddr, (uint64_t)fixups->linkedit_vmsize,
	       (uint64_t)fixups->linkedit_fileoff, (uint64_t)fixups->linkedit_filesize);
}

static void print_thread_entry(xnu_macho_u32 status, xnu_macho_u64 rip)
{
	const char *status_name;

	switch (status) {
	case XNU_MACHO_X86_64_THREAD_STATE_ABSENT:
		status_name = "absent";
		break;
	case XNU_MACHO_X86_64_THREAD_STATE_VALID:
		status_name = "valid";
		break;
	case XNU_MACHO_X86_64_THREAD_STATE_UNSUPPORTED:
		status_name = "unsupported";
		break;
	case XNU_MACHO_X86_64_THREAD_STATE_MALFORMED:
		status_name = "malformed";
		break;
	case XNU_MACHO_X86_64_THREAD_STATE_DUPLICATE:
		status_name = "duplicate";
		break;
	default:
		status_name = "unknown";
		break;
	}
	printf("{\"status\":\"%s\"", status_name);
	if (status == XNU_MACHO_X86_64_THREAD_STATE_VALID)
		printf(",\"source\":\"LC_UNIXTHREAD.x86_THREAD_STATE64.RIP\","
		       "\"flavor\":4,\"count\":42,\"declared_rip\":\"0x%016" PRIx64 "\"",
		       (uint64_t)rip);
	putchar('}');
}

static void print_outer_segments(const unsigned char *file, unsigned long size)
{
	static struct xnu_macho_x86_64_segment segments[MAX_OUTER_SEGMENTS];
	unsigned int i, count;
	int err;

	err = xnu_macho_x86_64_inspect_outer_segments(file, size, segments,
						    MAX_OUTER_SEGMENTS, &count);
	printf(",\"outer\":{\"segment_result\":%d,\"segments\":[", err);
	for (i = 0; i < count; i++) {
		if (i)
			putchar(',');
		print_segment(&segments[i], 1);
	}
	printf("]}");
}

static const char *member_audit_failure_stage_name(xnu_macho_u32 stage)
{
	switch (stage) {
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NONE:
		return "none";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_INVALID_ARGUMENT:
		return "invalid_argument";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_OUTER_HEADER:
		return "outer_header";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_NOT_FILESET:
		return "not_fileset";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_OUTER_SEGMENTS:
		return "outer_segments";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_ENTRY_COMMAND:
		return "fileset_entry_command";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_HEADER:
		return "member_header";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_COMMANDS:
		return "member_commands";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_BACKING:
		return "member_backing";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_ENTRY_COUNT:
		return "entry_count";
	case XNU_MACHO_X86_64_MEMBER_AUDIT_FAILURE_MEMBER_SYMBOLS:
		return "member_symbols";
	default:
		return "unknown";
	}
}

static void print_fileset(const struct xnu_macho_x86_64_info *info,
			  const unsigned char *file, unsigned long size,
			  int audit_members,
			  int member_audit_result,
			  const struct xnu_macho_x86_64_fileset_member_audit *member_audit)
{
	unsigned int i;

	printf("{\"status\":\"accepted\",\"parser_result\":0,"
	       "\"file_type\":%u,\"cpu_subtype\":%u,"
	       "\"load_command_count\":%u,\"load_command_bytes\":%u,"
	       "\"fileset_entry_count\":%u,\"chained_fixups\":",
	       info->file_type, info->cpu_subtype, info->load_command_count,
	       info->load_command_bytes, info->fileset_entry_count);
	print_fixups(&info->fileset_fixups);
	printf(",\"thread_entry\":");
	print_thread_entry(info->fileset_thread_state64_status,
			   info->fileset_thread_rip);
	print_outer_segments(file, size);
	if (audit_members) {
		printf(",\"member_backing_audit\":{\"status\":\"%s\",\"result\":%d,"
		       "\"fileset_entry_count\":%u,\"audited_member_count\":%u,"
		       "\"backed_member_count\":%u,\"external_file_backed_segment_count\":%u,"
		       "\"member_with_symtab_count\":%u,\"member_with_linkedit_count\":%u,"
		       "\"member_with_nonempty_nlist_count\":%u,"
		       "\"duplicate_symtab_command_count\":\"%" PRIu64 "\","
		       "\"duplicate_linkedit_segment_count\":\"%" PRIu64 "\","
		       "\"nlist_span_count\":\"%" PRIu64 "\","
		       "\"nlist_entry_count\":\"%" PRIu64 "\","
		       "\"nlist_byte_count\":\"%" PRIu64 "\","
		       "\"nlist_span_overlap_pair_count\":\"%" PRIu64 "\","
		       "\"nlist_span_overlap_analysis_complete\":%s,"
		       "\"failure_result\":%d,\"failure_stage\":\"%s\","
		       "\"failed_member_ordinal\":%u,\"failed_member_location_valid\":%s,"
		       "\"failed_member_fileoff\":",
		       member_audit_result ? "rejected" : "accepted",
		       member_audit_result, member_audit->fileset_entry_count,
		       member_audit->audited_member_count,
		       member_audit->backed_member_count,
		       member_audit->external_file_backed_segment_count,
		       member_audit->member_with_symtab_count,
		       member_audit->member_with_linkedit_count,
		       member_audit->member_with_nonempty_nlist_count,
		       (uint64_t)member_audit->duplicate_symtab_command_count,
		       (uint64_t)member_audit->duplicate_linkedit_segment_count,
		       (uint64_t)member_audit->nlist_span_count,
		       (uint64_t)member_audit->nlist_entry_count,
		       (uint64_t)member_audit->nlist_byte_count,
		       (uint64_t)member_audit->nlist_span_overlap_pair_count,
		       member_audit->nlist_span_overlap_analysis_complete ? "true" : "false",
		       member_audit->failure_result,
		       member_audit_failure_stage_name(member_audit->failure_stage),
		       member_audit->failed_member_ordinal,
		       member_audit->failed_member_location_valid ? "true" : "false");
		if (member_audit->failed_member_location_valid)
			printf("\"0x%016" PRIx64 "\"", (uint64_t)member_audit->failed_member_fileoff);
		else
			printf("null");
		printf(",\"failed_member_vmaddr\":");
		if (member_audit->failed_member_location_valid)
			printf("\"0x%016" PRIx64 "\"",
			       (uint64_t)member_audit->failed_member_vmaddr);
		else
			printf("null");
		putchar('}');
	}
	printf(",\"kernel\":{\"file_type\":%u,\"cpu_subtype\":%u,"
	       "\"load_command_count\":%u,\"load_command_bytes\":%u,"
	       "\"fileoff\":\"0x%016" PRIx64 "\",\"vmaddr\":\"0x%016" PRIx64 "\",\"chained_fixups\":",
	       info->kernel_entry_filetype, info->kernel_entry_cpusubtype,
	       info->kernel_entry_ncmds, info->kernel_entry_sizeofcmds,
	       (uint64_t)info->kernel_entry_fileoff,
	       (uint64_t)info->kernel_entry_vmaddr);
	print_fixups(&info->kernel_entry_fixups);
	printf(",\"thread_entry\":");
	print_thread_entry(info->kernel_entry_thread_state64_status,
			   info->kernel_entry_thread_rip);
	printf(",\"segments\":[");
	for (i = 0; i < info->kernel_entry_segment_count; i++) {
		if (i)
			putchar(',');
		print_segment(&info->segments[i], 1);
	}
	puts("]}}");
}

int main(int argc, char **argv)
{
	static const unsigned char magic64_le[] = { 0xcf, 0xfa, 0xed, 0xfe };
	static const unsigned char fileset_le[] = { 0x0c, 0, 0, 0 };
	struct xnu_macho_x86_64_info info;
	struct xnu_macho_x86_64_fileset_member_audit member_audit = { 0 };
	struct stat st;
	const unsigned char *file;
	const char *input_path;
	size_t size;
	int fd, err, audit_members = 0, member_audit_result = 0;

	if (argc == 2) {
		input_path = argv[1];
	} else if (argc == 3 && !strcmp(argv[1], "--audit-fileset-members")) {
		audit_members = 1;
		input_path = argv[2];
	} else {
		return 2;
	}
	fd = open(input_path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
	if (fd < 0)
		return 2;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
	    (uintmax_t)st.st_size > MAX_COLLECTION_SIZE) {
		close(fd);
		return 2;
	}
	size = (size_t)st.st_size;
	file = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (file == MAP_FAILED)
		return 2;

	if (size < 16 || memcmp(file, magic64_le, sizeof(magic64_le)) ||
	    memcmp(file + 12, fileset_le, sizeof(fileset_le))) {
		puts("{\"status\":\"not_fileset\",\"parser_result\":null}");
	} else {
		err = xnu_macho_x86_64_parse(file, (unsigned long)size, &info);
		if (err)
			printf("{\"status\":\"parser_rejected\",\"parser_result\":%d}\n", err);
		else {
			if (audit_members)
				member_audit_result = xnu_macho_x86_64_audit_fileset_members(
					file, (unsigned long)size, &member_audit);
			print_fileset(&info, file, (unsigned long)size,
				       audit_members, member_audit_result,
				       &member_audit);
		}
	}
	munmap((void *)file, size);
	return fflush(stdout) == EOF || ferror(stdout) ? 2 : 0;
}

# SPDX-License-Identifier: GPL-2.0-only
"""Read and validate x86_64 BootKC chains without applying a fixup."""

from bisect import bisect_right
from collections import Counter
import struct


MACH_HEADER_64 = struct.Struct("<8I")
LOAD_COMMAND = struct.Struct("<2I")
SEGMENT_COMMAND_64 = struct.Struct("<II16s4Q4I")
FIXUPS_HEADER = struct.Struct("<7I")
STARTS_SEGMENT = struct.Struct("<IHHQIH")
U16 = struct.Struct("<H")
U32 = struct.Struct("<I")
U64 = struct.Struct("<Q")
MAX_U64 = (1 << 64) - 1
LC_SEGMENT_64 = 0x19
TARGET_MASK = (1 << 30) - 1
DYLD_CHAINED_PTR_X86_64_KERNEL_CACHE = 11
DYLD_CHAINED_PTR_START_NONE = 0xFFFF
DYLD_CHAINED_PTR_START_MULTI = 0x8000


class FixupError(ValueError):
    """The outer fixup payload is malformed or outside the inspection profile."""


def outer_segments(image, *, file_size=None):
    """Read segment commands from a full image or from its load-command prefix."""
    if file_size is None:
        file_size = len(image)
    if len(image) < MACH_HEADER_64.size:
        raise FixupError("truncated outer Mach-O header")
    magic, cpu, _, file_type, ncmds, command_bytes, _, _ = MACH_HEADER_64.unpack_from(image)
    if (magic, cpu, file_type) != (0xFEEDFACF, 0x01000007, 12):
        raise FixupError("expected a little-endian x86_64 Mach-O fileset")
    cursor = MACH_HEADER_64.size
    end = cursor + command_bytes
    if end > len(image) or ncmds * LOAD_COMMAND.size > command_bytes:
        raise FixupError("outer load commands exceed the file")

    segments = []
    for _ in range(ncmds):
        if end - cursor < LOAD_COMMAND.size:
            raise FixupError("truncated outer load command")
        command, size = LOAD_COMMAND.unpack_from(image, cursor)
        if size < LOAD_COMMAND.size or size % 8 or size > end - cursor:
            raise FixupError("invalid outer load command extent")
        if command == LC_SEGMENT_64:
            if size < SEGMENT_COMMAND_64.size:
                raise FixupError("truncated outer segment command")
            _, _, name, vmaddr, vmsize, fileoff, filesize, _, initprot, _, _ = (
                SEGMENT_COMMAND_64.unpack_from(image, cursor)
            )
            if vmaddr + vmsize > 1 << 64 or fileoff + filesize > file_size:
                raise FixupError("outer segment range exceeds its address space")
            segments.append((name.rstrip(b"\x00"), vmaddr, vmsize, fileoff, filesize, initprot))
        cursor += size
    if cursor != end:
        raise FixupError("outer load command count does not match its extent")
    return segments


def target_layout(segments):
    """Index half-open VM ranges and distinguish file-backed bytes from zero-fill."""
    mapped_events = Counter()
    backed_events = Counter()
    ends = set()
    for _, vmaddr, vmsize, _, filesize, _ in segments:
        if not vmsize:
            continue
        end = vmaddr + vmsize
        ends.add(end)
        mapped_events[vmaddr] += 1
        mapped_events[end] -= 1
        if filesize:
            backed_events[vmaddr] += 1
            backed_events[vmaddr + min(filesize, vmsize)] -= 1

    boundaries = sorted(mapped_events.keys() | backed_events.keys())
    coverage = []
    mapped = backed = 0
    for address in boundaries:
        mapped += mapped_events[address]
        backed += backed_events[address]
        if not mapped:
            coverage.append("unmapped")
        elif mapped > 1:
            coverage.append("overlapping_segments")
        else:
            coverage.append("file_backed" if backed else "zero_fill")
    return boundaries, coverage, ends


def target_kind(address, layout):
    if address > MAX_U64:
        return "overflow"
    boundaries, coverage, ends = layout
    index = bisect_right(boundaries, address) - 1
    kind = coverage[index] if index >= 0 else "unmapped"
    if kind == "unmapped" and address in ends:
        return "at_segment_end"
    return kind


def inspect_outer_fixups(image, dataoff, datasize, *, require_primary_file_backed=False,
                         visit_word=None):
    """Use the accepted outer extent from the C fileset inspector."""
    if dataoff < 0 or datasize < FIXUPS_HEADER.size or dataoff + datasize > len(image):
        raise FixupError("outer fixup payload exceeds the file")
    segments = outer_segments(image)
    text_addresses = [vmaddr for name, vmaddr, *_ in segments if name == b"__TEXT"]
    if len(text_addresses) != 1:
        raise FixupError("expected one outer __TEXT segment")
    text_address = text_addresses[0]
    # PE_set_kc_header() uses the lowest segment VM address, even if a segment
    # is empty. It is independent of the __TEXT-relative starts table.
    primary_base = min(segment[1] for segment in segments)
    layout = target_layout(segments)

    version, starts, imports, symbols, import_count, import_format, symbol_format = (
        FIXUPS_HEADER.unpack_from(image, dataoff)
    )
    if version != 0 or import_count or symbol_format or import_format not in (0, 1, 2, 3):
        raise FixupError("unsupported outer fixup header version or imports")
    # The cache chains contain rebases only. Either omit both empty table
    # offsets or delimit the starts region with the first empty table.
    starts_end = imports if imports else datasize
    if (starts < FIXUPS_HEADER.size or starts % 4 or starts + U32.size > starts_end
        or (imports or symbols) and not starts <= imports <= symbols <= datasize):
        raise FixupError("outer fixup header offsets are out of order or bounds")

    starts_file_offset = dataoff + starts
    starts_size = starts_end - starts
    seg_count, = U32.unpack_from(image, starts_file_offset)
    table_size = U32.size * (seg_count + 1)
    if seg_count != len(segments) or table_size > starts_size:
        raise FixupError("outer starts table does not cover the segment command order")

    records = []
    for index, (_, vmaddr, vmsize, fileoff, filesize, initprot) in enumerate(segments):
        record_offset, = U32.unpack_from(image, starts_file_offset + U32.size * (index + 1))
        if not record_offset:
            continue
        if (record_offset % 2 or record_offset < table_size
            or record_offset + STARTS_SEGMENT.size > starts_size):
            raise FixupError("outer segment starts record is out of bounds")
        record_file_offset = starts_file_offset + record_offset
        size, page_size, pointer_format, segment_offset, _, page_count = (
            STARTS_SEGMENT.unpack_from(image, record_file_offset)
        )
        if (size % 2 or size < STARTS_SEGMENT.size + U16.size * page_count
            or record_offset + size > starts_size):
            raise FixupError("outer page starts exceed their record")
        if pointer_format != DYLD_CHAINED_PTR_X86_64_KERNEL_CACHE:
            raise FixupError(f"unsupported outer chained pointer format {pointer_format}")
        if page_size not in (4096, 16384):
            raise FixupError(f"unsupported outer chained page size {page_size}")
        if (segment_offset != ((vmaddr - text_address) & MAX_U64)
            or not 0 < page_count <= (vmsize + page_size - 1) // page_size):
            raise FixupError("outer starts record does not match its segment's VM extent")
        records.append((record_offset, size, page_size, page_count, vmaddr, fileoff,
                        min(vmsize, filesize), initprot))

    if not records:
        raise FixupError("outer starts table has no chained records")
    record_end = table_size
    for record_offset, size, *_ in sorted(records):
        if record_offset < record_end:
            raise FixupError("outer segment starts records overlap")
        record_end = record_offset + size

    cache_levels = Counter()
    page_sizes = Counter()
    target_counts = Counter()
    destination_protections = Counter()
    chains = pointer_count = authenticated = 0
    max_chain = page_split_words = 0
    for record_offset, _, page_size, page_count, vmaddr, fileoff, file_backed_size, initprot in records:
        page_sizes[page_size] += 1
        page_starts = starts_file_offset + record_offset + STARTS_SEGMENT.size
        previous_word_end = 0
        for page_index in range(page_count):
            start, = U16.unpack_from(image, page_starts + U16.size * page_index)
            if start == DYLD_CHAINED_PTR_START_NONE:
                continue
            if start & DYLD_CHAINED_PTR_START_MULTI:
                raise FixupError("multiple outer chains on one page are unsupported")

            page_base = page_index * page_size
            page_end = page_base + page_size
            word_offset = page_base + start
            chain_length = 0
            while True:
                word_end = word_offset + U64.size
                if word_offset >= page_end:
                    raise FixupError("outer chain advances beyond its starting page")
                if word_end > file_backed_size:
                    raise FixupError("outer chain word leaves its file-backed segment")
                if word_offset < previous_word_end:
                    raise FixupError("overlapping words within outer chains")
                word, = U64.unpack_from(image, fileoff + word_offset)
                previous_word_end = word_end
                chain_length += 1
                # Record the Mach-O declaration at the write destination.
                # This is independent of the pointer target and live PTE permissions.
                destination_protections[initprot] += 1
                cache_level = (word >> 30) & 3
                is_authenticated = word >> 63
                cache_levels[cache_level] += 1
                authenticated += is_authenticated
                if is_authenticated:
                    kind = "authenticated"
                elif cache_level:
                    kind = "other_cache"
                else:
                    kind = target_kind(primary_base + (word & TARGET_MASK), layout)
                target_counts[kind] += 1
                if require_primary_file_backed and kind != "file_backed":
                    raise FixupError(f"unsupported primary file-backed fixup target: {kind}")
                if visit_word is not None:
                    visit_word(vmaddr + word_offset, fileoff + word_offset,
                               initprot, word, primary_base + (word & TARGET_MASK))
                step = (word >> 51) & 0xFFF
                if not step:
                    # The eight-byte terminal word may straddle the page if both
                    # portions are file backed in this segment.
                    page_split_words += word_end > page_end
                    break
                word_offset += step
            chains += 1
            pointer_count += chain_length
            max_chain = max(max_chain, chain_length)

    if require_primary_file_backed and not pointer_count:
        raise FixupError("primary file-backed fixup profile requires at least one word")

    return {
        "pointer_format": DYLD_CHAINED_PTR_X86_64_KERNEL_CACHE,
        "segment_count": seg_count,
        "segments_with_starts": len(records),
        "page_size_segments": dict(sorted(page_sizes.items())),
        "chains": chains,
        "chain_words": pointer_count,
        "destination_words_by_initprot": {
            f"0x{bits:x}": words for bits, words in sorted(destination_protections.items())
        },
        "page_split_terminal_words": page_split_words,
        "max_words_per_chain": max_chain,
        "cache_level_words": dict(sorted(cache_levels.items())),
        "authenticated_words": authenticated,
        "primary_base_unslid": f"0x{primary_base:016x}",
        "target_words": dict(sorted(target_counts.items())),
    }


def rehearse_primary_fixups(source, staged, dataoff, datasize, *, slide, staged_vm_base):
    """Apply the validated primary chains to a private copy of a staged image."""
    rebased = bytearray(staged)

    def apply(vmaddr, fileoff, initprot, word, target):
        if initprot != 3:
            raise FixupError("rebase destination must be declared read/write and non-executable")
        if fileoff < dataoff + datasize and dataoff < fileoff + U64.size:
            raise FixupError("rebase destination overlaps the chained fixup metadata")
        offset = vmaddr + slide - staged_vm_base
        if not 0 <= offset <= len(rebased) - U64.size:
            raise FixupError("rebase destination is outside the staged image")
        if U64.unpack_from(rebased, offset)[0] != word:
            raise FixupError("staged chain word differs from the source or was already written")
        slid_target = target + slide
        if not 0xffff800000000000 <= slid_target <= MAX_U64:
            raise FixupError("slid rebase target is outside the canonical high half")
        if not 0 <= slid_target - staged_vm_base < len(rebased):
            raise FixupError("rebase target is outside the staged image")
        U64.pack_into(rebased, offset, slid_target)

    report = inspect_outer_fixups(source, dataoff, datasize,
                                  require_primary_file_backed=True, visit_word=apply)
    return rebased, report["chain_words"]

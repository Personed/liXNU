# x86_64 XNU entry ABI source pin

## Status and scope

This is a source-level record for the native x86_64 hosted-XNU port. It pins the public XNU entry protocol used by the x86_64 machine layer so review does not infer a handoff from ARM64 code or from `LC_UNIXTHREAD` alone. It does not load, patch, or execute XNU and does not confirm that a future Tahoe artifact was built from this configuration.

Pinned input: public XNU tag `xnu-12377.121.6`, commit `ac9718fb1af618d5ce8678d0dc6e8a58f252216f`. The relevant files are `osfmk/x86_64/start.s`, `osfmk/x86_64/boot_pt.c`, `osfmk/i386/i386_init.c`, `osfmk/i386/pmap.h`, `osfmk/i386/seg.h`, and `pexpert/pexpert/i386/boot.h` in that commit.

## BSP entry protocol

The BSP entry symbols are `_start` and `pstart` in `osfmk/x86_64/start.s`. They label the same entry sequence in the pinned source.

The source-declared entry environment is:

- 32-bit protected mode;
- paging disabled;
- flat code/data/stack segments with base zero and a 4 GiB limit;
- `%eax` contains the kernbootstruct pointer. Early startup copies it to `%edi` and later passes it to `vstart()` as the first argument. The 32-bit value is the boot-argument physical/linear address used before paging is enabled; the source does not pin the upper 32 bits of the 64-bit destination register when the CPU enters long mode, so the host/loader must establish that state explicitly in the implementation contract;
- the initial `%esp` is the low 32 bits of `low_eintstack`, a boot stack in the kernel's `__HIB` data area. The value is not supplied by the caller;
- the pinned source does not state the incoming interrupt-enable, NMI, or debug-register state as part of this entry comment. Those inputs remain unpinned and must not be invented by the loader.

The entry sequence then:

1. loads `protected_mode_gdtr`, whose entries come from XNU's own `master_gdt` copy in `__HIB`;
2. rebases the static zero-based `BootPML4` and `BootPDPT` entries by the low address of `BootPML4`;
3. enables PAE in CR4, long mode and NXE in EFER, loads CR3 with `BootPML4`, enables paging and write-protect in CR0, and far-jumps to `KERNEL64_CS`;
4. clears SS/DS/ES/FS/GS after the long-mode transition;
5. initializes the stack canary, raises the boot stack into the kernel high window, aligns RSP, zeroes RBP, and calls `_vstart` with `%edi` still carrying the boot-argument physical address.

`KERNEL64_CS` is selector `0x08`; `KERNEL64_SS` is `0x10`; `KERNEL32_CS` is `0x50`; `KERNEL_DS` is `0x68`. `KERNEL_PML4_INDEX` is 511. `KERNEL_BASE` is the negative top-of-address-space constant derived from `NBPML4 * KERNEL_PML4_COUNT` in `osfmk/i386/pmap.h`; use the build's generated `assym.s` values for the exact artifact rather than copying a numeric constant from this note.

## Bootstrap page tables and memory layout

`osfmk/x86_64/boot_pt.c` defines static bootstrap tables in `__HIB,__bootPT`. The comment requires these tables at the base of the kernel and specifically at the base of `__HIB`.

The pinned table shape is:

- `BootPML4[0]` and `BootPML4[KERNEL_PML4_INDEX]` both point at `BootPDPT` before the physical-base rebase;
- `BootPDPT[0..3]` point at four page-directory pages;
- `BootPTD` contains 2048 large-page entries, each mapping a 2 MiB page, for a 4 GiB identity range;
- because PML4 slot 0 and slot 511 initially use the same PDPT chain, the low identity mapping and the top kernel-slot mapping initially mirror the same low physical memory.

The hosted bootstrap page directory builder emits that four-page `BootPTD`
layout with present leaves only within a single caller-owned physical
reservation. The reservation must be aligned to 2 MiB. The loader must first
verify the table offset against the selected artifact and place every early
object and allocation in the reservation. This covers the initial directory.
`Idle_PTs_init()` later creates a new root. In unmodified XNU, its kernel
alias starts at physical zero and covers the space up to the fixed-table
allocation. The physmap creates a separate alias from physical zero through
the advertised memory plus an MMIO allowance. A hosted implementation must
leave entries outside the reservation absent in both aliases and keep
physical offsets intact for `PHYSMAP_PTOV()`. ACPI or device addresses
outside that reservation would need an explicit platform design.

The page table audit checks a stable copy of each proposed four-level
root. It bounds every reachable table to the supplied snapshot and every
present 4 KiB or 2 MiB physical span to the owned region. Low and high
aliases can share table pages. Virtual placement of entry code, stacks,
return code and boot metadata, page permissions, and mappings created
after entry require separate validation.

This means the entry is not a normal Linux long-mode kernel call. A host implementation either has to reproduce the expected protected-mode/paging-disabled entry environment, or patch/replace this entry sequence with an explicitly reviewed long-mode handoff. Both choices affect control-register ownership, the GDT/IDT, the kernel image's physical placement, interrupt masking, rollback, and the exact interpretation of `boot_args`. Neither is authorized by this document.

## Boot arguments consumed early

Compile the local wire types against the original header from the pinned
source tree before using them in a hosted handoff:

```sh
bash tests/x86_64/test-x86-boot-args-source-pin.sh /path/to/xnu/pexpert/pexpert/i386/boot.h
```

The check verifies the header hash and compares the structure sizes,
alignment, field offsets, field sizes and boot constants on x86_64. It
covers `boot_args`, both video layouts and the EFI memory descriptor.
For a future target source revision, review the layout before updating
the header hash. A pass for this source pin verifies the public 26.5 layout.

`pexpert/pexpert/i386/boot.h` defines a 4096-byte `boot_args`. Version 2 revision 0 is the base layout; revision 1 adds `KC_hdrs_vaddr` and the authenticated-root-volume fields. Early `vstart()` reads at least `Revision`, `Version`, `CommandLine`, the physical memory-map pointer/size/descriptor fields, `kaddr`, `ksize`, `efiRuntimeServices*`, `deviceTreeP`, `deviceTreeLength`, `kslide`, `PhysicalMemorySize`, and `KC_hdrs_vaddr` before or during platform and page-table initialization.

`vstart()` treats a nonzero first argument as the BSP boot-argument physical address, computes the initial physical-free point as `kaddr + ksize`, and later converts the argument pointer with `ml_static_ptovirt()`. A null first argument is the non-boot-CPU protocol. PR #108's validation-only `boot_args` layout work is relevant input, but it does not by itself establish the physical memory map, kernel placement, or handoff state required here.

The core placement preflight takes the contiguous physical reservation from the host. It requires disjoint boot arguments, EFI map, and ADT below the image and checks that the image and bootstrap budget fit in the reservation. The budget begins at the page-rounded image end, where `vstart()` starts allocating before it reads the EFI memory map. The placement check bounds the initial `fillkpt()` write by the selected build's `NKPT` capacity. It also checks the page table budget for the largest physmap randomization offset and the image's `__HIB` extent, within the table counts in `Idle_PTs_init()`. The loader must obtain `NKPT` and the `__HIB` size from the selected build, confirm this non-KASAN allocation sequence, and hold the reservation throughout XNU execution. Builds that move the allocation start before `Idle_PTs_init()` need their own placement calculation.

Placement requires a nonzero `PhysicalMemorySize` up to the pinned `K64_MAXMEM` of 2 TiB. Development and debug builds check that ceiling before setting up the physmap, and the pinned release build uses it as the default allocator cap. The core argument builder only checks the wire layout and allows a zero placeholder before placement.

The EFI map builder uses that validated placement to emit two EFI v1 descriptors for one contiguous Linux-owned reservation. The reserved descriptor runs from the reservation base through the rounded image and the full bootstrap budget. The conventional descriptor starts at the next available page and ends at the reservation boundary. The caller establishes ownership and supplies the selected build's bootstrap budget. The builder produces descriptor bytes in a separate buffer for preflight.

### Primary BootKC placement check

The fileset placement fixture uses boot_args v2/rev1 with a low physical address in `KC_hdrs_vaddr`. The pinned `vstart()` uses `ml_static_ptovirt()` to obtain the outer Mach-O header. The helper checks that the high alias maps that header, the embedded kernel header, and the outer `__LINKEDIT` chained-fixup blob to the expected staged physical bytes inside `kaddr` plus `ksize`. The outer and kernel headers need writable supervisor mappings because XNU adjusts load-command addresses there. The fixup blob needs a supervisor mapping. A nonzero `kslide` must agree with the pinned `i386_vm_init()` check against `kaddr`. [Pinned XNU entry](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/i386/i386_init.c#L621-L673) · [Pinned slide check](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/i386/i386_vm_init.c#L276-L296)

`xnu_x86_boot_kc_prepare()` can derive a separate revision-1 candidate from a
revision-0 core fixture and validates the header/fixup placement before
returning it. It rejects overlapping input/output, unrepresentable addresses,
and nonzero revision-1-only input fields; a failed placement clears the
candidate. The caller must keep all input objects distinct and separately
verify staged bytes, complete entry state, fixups, and host recovery. The
experimental hosted page-table patch still accepts revision 0 only; this
preparation routine does not relax that gate or enable a handoff.

`xnu_x86_boot_kc_verify_staged()` separately parses all outer segments from
the supplied collection into caller-owned scratch space and checks every
file-backed span and zero-filled tail at its slid physical offset in the
staged image. It requires exactly one null-padded `__TEXT` segment and requires
that segment to cover the complete header at `KC_hdrs_vaddr`. It rejects
overlapping inputs, overlapping segment ranges, missing header placement,
truncation and byte mismatches. The caller must
authenticate and keep the source and image stable through subsequent use and
prove that their backing storage is independent; virtual range checks cannot
detect aliases. `verify-bootkc-staged --verify-zero-gaps` also requires all
bytes before, between, and after the outer segment spans to be zero. The Tahoe
OTA audit runs this check on the pre-rebase image. Page-table mappings,
runtime fixups, and the XNU transition require separate validation.

`xnu_x86_boot_kc_validate_entry_span()` can separately validate a caller-chosen
nonempty window starting at the outer entry RIP. It requires the whole window
inside one executable file-backed segment and checks the supervisor-executable
mapping across every page. The existing single-byte check remains available.
The caller must still bind the inspected metadata and bytes to the same image;
a successful window check does not establish the entry ABI or recovery.

`xnu_x86_boot_kc_validate_primary_target()` checks a supplied format-11
unauthenticated primary-cache word against the complete outer segment list.
It uses the lowest segment VM address as the base and requires the requested
access span to be file-backed and mapped to owned physical bytes with the
requested supervisor permissions. It does not prove the word is in a valid
chain, inspect the target's contents, apply rebases, or validate full root
ownership. The caller must first validate BootKC placement with the same
arguments, layout and snapshot, bind the word and metadata to the same stable
image, and audit and retain the snapshot before use.

`xnu_x86_boot_kc_validate_primary_chains()` walks the bounded format-11 starts
and words before rebasing. It rejects malformed or overlapping records,
unsupported authenticated/non-primary words, unbacked targets and words that
lack writable supervisor mappings, including a terminal word split across
pages. It also rejects words overlapping the fixup payload, which XNU reads
again while rebasing. Target mapping covers one byte; later dereferences require their own
span and protection checks. The preflight caps page entries and words at one
million each and may be expensive; it is not wired into the native entry path.
It assumes the caller has bound and retained the source, staged bytes, segment
list, metadata and full audited page-table snapshot together.

For the Intel 25G342 OTA BootKC, the [CI inventory](https://github.com/Personed/liXNU/actions/runs/46313990442/job/141506537134)
recorded 621 outer segments and 401,600 format-11 chained words. All were
unauthenticated level-zero pointers whose targets were file-backed; five
terminal words crossed a page boundary. This is evidence about the inspected
source bytes, not proof that XNU's runtime rebase has executed safely.

The OTA staging CI also invokes the C chain preflight on the downloaded
collection after verifying the source and staged bytes. It constructs an
uninstalled, synthetic owned page-table snapshot and checks the source chains
against that snapshot. It compares the C walk's completed-word count with the
independent Python inventory. This preflight only inspects the synthetic
snapshot and the collection.

The staging planner's `--rehearse-fixups` option computes the format-11
primary rebases in a separate non-executable copy. It verifies each original
chain word at its staged destination and writes the slid primary base plus
the decoded target offset. The report records the written-word count and
the rebased image digest. The raw staging image retains the original encoded
words for the C preflight and the kernel's rebase routine. The planner
rechecks the headers and fixup payload after the rehearsal.
For the Intel 25G342 OTA collection at slide `0x02000000`, the 401,600
rebased words produced SHA-256
`444b1777b3d97e565172c4a46241edee29d493e1b45f1d8fa0954462c0ca02ae`.
The OTA workflow checks this digest separately from the raw staging digest.

The Intel BootKC in the verified 25G342 OTA has an embedded `__TEXT` at VM `0xffffff80002e8000` and file offset `0xe8000`. Its `__HIB` starts at the earlier VM `0xffffff8000100000` and the later file offset `0x126c000`. A flat copy of the collection cannot preserve those relative locations. The outer fixup blob starts at file offset `0x406b928`. XNU looks it up by adding `0xd67928` to the slid outer `__LINKEDIT` VM address, which gives unslid VM `0xffffff800416b928`. The fixture uses these observed member and fixup offsets with synthetic outer `__TEXT`, slides, and page tables. It fails when only the flat-copy location remains mapped. [25G342 OTA inspection](https://github.com/Personed/liXNU/pull/222#issuecomment-7232007136) · [Pinned fixup address calculation](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/mach/dyld_kernel_fixups.h#L268-L294)

XNU derives the slide from the embedded kernel's first load command. The parser records whether that command is `LC_SEGMENT_64` even when other commands precede the first reported segment. The placement helper requires this flag and verifies that the first segment starts at the embedded header's file and VM addresses.

An artifact-specific caller still needs to read the outer `__TEXT` placement, verify the staged bytes and complete segment and member layout, and establish the EFI split between kernel pre-rebase and XNU's collection rebase. The helper does not inspect or apply the chains. It is compiled separately from the refusal stub and does not authorize entry.

## AP entry protocol boundary

`slave_pstart` is the AP protected-mode entry. It explicitly clears `%edi`, uses `mp_slave_stack + PAGE_SIZE`, then joins the same long-mode transition and calls `vstart(0)`. It is reached through XNU's real-mode bootstrap installation path, not through the BSP contract. AP startup, ACPI topology, APIC ownership, IPI delivery, and Linux CPU hotplug interaction are separate design gates and are not pinned here.

## Consequences for the native port

- `LC_UNIXTHREAD.x86_THREAD_STATE64.RIP` remains insufficient evidence of the executable handoff. The actual artifact's symbols, Mach-O/fileset layout, link addresses, and build configuration must be compared with this source pin before any transition design is accepted.
- A correct implementation must pin whether it reproduces the documented protected-mode entry or uses a patched long-mode entry. Reproducing the original protocol requires a controlled CR0/CR4/EFER/GDT/CR3 transition away from Linux's long-mode environment. Patching the protocol requires an architecture-specific XNU patch and a new reviewed handoff contract.
- The FKI x86_64 context ABI must represent more than user-thread GPRs if it ever describes this transition: at minimum it must distinguish protected-mode and long-mode state and account for CR0, CR3/PCID, CR4, EFER, GDTR/IDTR, segment selectors/bases, RIP/RSP/RFLAGS, interrupt/preemption ownership, and enabled XSAVE state. That ABI is still undefined.
- Until the artifact, memory layout, exception ownership, and FKI context transaction are reviewed, `xnu.ko` must remain fail-closed and `fki_caps()` must remain zero on x86_64.

## Artifact entry-sequence evidence

Observed evidence, not a permanent artifact identity: GitHub Actions run `46093856471` produced Intel-native `kernel.development` with SHA-256 `f2c1aa9305e646a21ea88079d852f9f56d7b97f00d274b2b14e6a24c6b1fdb96`. Its inspector identified `__HIB,__text` entry file offset `0x10ed000`. A read-only decode of that run's bytes showed the pinned protected-mode sequence: boot-argument copy to `%edi`, initial stack/GDT setup, `BootPML4`/`BootPDPT` physical-base rebasing, CR4.PAE, EFER LME/NXE, CR3, CR0 paging/write-protect, a selector-`0x08` far jump, and long-mode segment clearing. Artifact hashes are run-specific evidence, not stable input pins.

Automatically verified fact going forward: the read-only artifact verifier now parses the entry bytes of each artifact built in its own CI run and requires that semantic sequence, while treating link-dependent immediates as aligned/related values rather than fixed bytes. It also pins the post-far-jump path through the high-half `_vstart` call. The verifier decodes the rel8 canary branches and fallback jump rather than comparing their displacements as opaque bytes, checks that the RIP-relative stack-canary target is an aligned qword in the low image window for `__DATA`, checks that the RIP-relative `_vstart` target lies in executable `__TEXT`, and requires the `KERNEL_BASE` immediate to match the entry address's high-half base. This is stronger structural evidence that the current artifact uses the unmodified protected-mode entry and source-pinned BSP canary/`vstart` path. It does not execute the artifact, prove Tahoe 26.7.3 runtime compatibility, or establish boot success. The built source remains XNU 26.5 while the runtime target is 26.7.3. Choosing protected-mode reproduction versus a patched long-mode handoff still requires the separate memory/control-register ownership design described above.

### Structural post-entry anchor and ownership split

The far-jump target `_start+0x5c` is only a structural anchor observed in the verified byte sequence. It is not an authorized entry point, and this verification does not make `XNU_PREBOOT_LONG` valid or production-safe. The FKI context ABI v1 continues to reject that profile and does not model entering XNU there.

| Obligation class | Source-pinned responsibility |
| --- | --- |
| Executed by XNU after the structural anchor | Clears SS/DS/ES/FS/GS, tests `%edi`, initializes the BSP stack canary with RDRAND or the source fallback, stores the canary, derives `_vstart`, raises and aligns the boot stack in the kernel high window, zeroes `%rbp`, and calls high-half `_vstart`. |
| Host-owned prerequisites before any future foreign entry | Exclusive physical memory and artifact placement; valid `boot_args`; bootstrap page tables and their exactly correct rebase state; CR3/control-register state; GDT descriptor contents and CS/selector state; low boot stack and `%edi` setup including upper-bit semantics; interrupt/RFLAGS/debug state; rollback and exactly-once ownership. |
| Not pinned or not established by this verifier | Incoming interrupt-enable, NMI, and debug-register state; production-safe CPU quiescence and recovery; runtime behavior of Tahoe 26.7.3; compatibility of source 26.5 with that runtime; the physical memory map and Linux ownership needed by a real loader; any authorization to enter `_start+0x5c` or another anchor. |

The next architectural decision remains memory/control-register ownership. It must be made independently of this static byte-sequence evidence before any long-mode handoff, protected-mode reproduction, patch, or loader experiment is considered.

## Validation of this record

This document was checked against the pinned public source commit named above. It is not evidence that Tahoe 26.7.3 uses unchanged binary entry code, that a kernel collection has the required layout, or that XNU can execute under Linux. The artifact hash/metadata prerequisite now has run-specific evidence and automatic entry-sequence verification as described above; the next evidence needed is a reviewed memory/control-register ownership design for the chosen entry strategy.

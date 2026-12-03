# Linux v6.12 bridge map audit fixture

This test-only probe checks the page-table comparison primitive needed by the
proposed bridge design. A test-only x86_64 hook in the disposable Linux
v6.12 `init/main.c` runs immediately after `mark_readonly()` and walks the
Linux master root at `init_mm.pgd`. It builds a sparse four-level synthetic
root from freshly allocated zeroed pages and walks that root directly in
memory. It never installs the synthetic root in CR3 and never reads or writes
CR3, CR4, GS, IDTR, sysvec state, or XNU.

The positive fixture compares one kernel text page and one ordinary direct-map
data page by VA-to-PA and effective RW, USER, and NX permissions after Linux
has applied its final text protections. It checks that the selected CEA NMI
stack guard is absent in both roots. Global-bit policy is separate: the Linux
source bit is recorded but not required to match; the marker records the Linux
G bit for the selected text and data leaves, and the synthetic leaf must have G
clear. Negative checks alter leaf and ancestor RW/NX bits, enable effective
USER access across the synthetic path, set the synthetic leaf G bit, and map the
guard page. Six permission mutations must fail the mapping comparator; a
separate guard policy must reject the mapped guard before the synthetic tree is
freed.

The follow-up record-map fixture applies the compile-only entry candidate
layout from patch 0008, then creates a test control record and four
vzalloc-backed 4-page ranges. It places the two reserved header words at the
top of the synthetic shim range and checks the record pointer, generation,
ARMED state, vector mask, pt_regs bounds, stack-range geometry, callback
address, and frame/scratch offsets. It maps the record and all 16 test pages
into the same software-only root and compares their physical backing and
effective permissions with init_mm.pgd. Each vzalloc area's trailing guard
must remain absent in both roots. Negative controls reject bad alignment,
generation, state, bounds, callback address, and delivered-vector values.

These four ranges and the record are synthetic fixture allocations. They are
not the live Linux task, hardirq, bridge, or shim stacks, and their lifetime is
only held across the fixture itself. The CSD/request-info addresses point to
dummy cookies in the record page; the pt_regs address points into zeroed test
memory; and the worker/callback addresses use a text anchor, not a live work
item or callback. The marker includes actual_linux_stack_bounds=not_checked
and stack_headroom=not_measured. The fixture never calls either candidate
entry symbol, installs an IDT, changes CR3, or enters XNU.

The test is limited to four-level paging with NX and without active memory
encryption. Other profiles fail closed. Its init_mm reads cover only the
selected stable addresses and do not establish a coherent snapshot of dynamic
kernel mappings. The walker trusts the kernel's init_mm root and its own
allocated table pages; it is not a parser for arbitrary or corrupted roots.

This fixture validates the walker, its comparison rules, and the synthetic
record/range layout only. It does not map the actual bridge text or stacks;
compare the actual Linux and bridge roots; validate the GDT/TSS/IST backing;
load or exercise an IST; check the active CPU CR3/PCID/TLB; enter XNU; measure
host integrity; or establish physical Intel/AMD acceptance. QEMU Haswell-v4
and EPYC-v4 runs are virtualized test profiles only. The x86 runtime remains
experimental and fail-closed.

The workflow fetches Linux v6.12 at the pinned archive SHA-256, applies the
bounded-reservation, ABI preflight, map-audit, compile-only entry candidate,
and record-map patches to the disposable source, builds a bzImage, and boots
only that fixture under TCG with a minimal static BusyBox initramfs. It
collects the candidate's linked disassembly and checks that it remains local
and unreferenced. The boot requires both in-kernel audit markers, guest-issued
poweroff, and QEMU shutdown markers.

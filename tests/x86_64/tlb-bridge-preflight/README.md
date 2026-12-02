# Linux v6.12 bridge ABI preflight (compile only)

This workflow builds pinned Linux v6.12 in CI and collects compile artifacts for the proposed hosted-XNU TLB bridge ABI. It does not boot the kernel or execute the fixture, a Linux sysvec wrapper, the bridge, or XNU.

The disposable source patch declares a test-only control-record candidate and uses C offsetof through Linux's generated asm-offsets path. Compile-time assertions pin the x86-64 pt_regs layout, record size/alignment, and the candidate RFLAGS sanitizer. The record stores the address of pt_regs, which remains separately on the Linux task stack. A local, unreferenced assembly fixture contains the v6.12 entry/return mitigation macros so the linked vmlinux and alternative replacement section can be inspected. It contains no call to sysvec_call_function* and no CR3/CR4/GS/IDTR writes.

The workflow also enables compiler .su output and records one synthetic pt_regs stack witness plus any matching Linux function entries found by the compiler. These are per-function static sizes only. They do not sum the full call chain, establish runtime high-water marks or headroom, or replace the stack guards and mapping audit required before a positive bridge.

Artifacts include the pinned source/patch/config hashes from the builder, generated offsets, the fixture disassembly, alternative replacement disassembly, and static stack-usage data. The workflow is compile-only; it launches no QEMU guest. The alternative sections are from the whole linked vmlinux; the collector does not attribute individual replacements to the fixture or observe runtime application.

This preflight is not an implementation or acceptance result. It does not validate the exact bridge ABI, mapping safety, Linux IRQ/RCU/lockdep behavior, callback service, host integrity, physical Intel/AMD hosts, or macOS Tahoe 26.7.3 (25G342). x86-64 remains experimental and fail-closed until independent review and later native hardware acceptance.
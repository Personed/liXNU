# Linux v6.12 bridge entry candidate (compile only)

The dedicated job in the #430 preflight workflow builds pinned Linux v6.12
source with the existing preflight and patch 0008. It links two local,
unreferenced assembly symbols for vectors 0xfb and 0xfc. The candidate record has a C-defined layout,
compile-time offset assertions, and assembly constants emitted through Linux
asm-offsets.

The entry fixture preserves the shim GPRs and three-word hardware frame while
RSP remains at the scratch slot, checks the parked generation and the named
vector-mask bit, stores the delivered vector, and attempts the target-local
ARMED-to-SERVICING compare-exchange. The successful path ends at ud2. This
slice does not change CR3/CR4, install an IDT, call a sysvec wrapper, load a
module, or enter XNU. The linked objects are not booted or executed.
The candidate is not safe to execute: it has no producer or runtime caller,
and it does not validate the record pointer's mapping, lifetime, or stack
bounds before dereferencing it.

The collector is separate from the #430 collector and checks the generated
layout, local symbol type and size, absence of external undefined references,
absence of incoming disassembled instruction references to the entry symbols, and the intended
terminal gate. It rejects calls, returns, indirect jumps, privileged state
transitions, and direct branches outside each local entry function. It records
disassembly, object relocations, alternatives, compiler stack-usage output,
and hashes. The outgoing-code-reference allowlist is empty for this first
entry-only slice.

The stack artifact reports a static source account: a 24-byte hardware frame,
one 8-byte RAX scratch push, then zero further pushes or calls before the
terminal gate. The .su file covers only a C witness. None of these values
establishes stack bounds, call-chain headroom, runtime high-water, or safe
return. A valid runtime wrapper path, negative control, stack measurements,
Apple source provenance, and physical Intel/AMD acceptance remain separate
gates. Native x86 stays experimental and fail-closed.

# x86_64 Linux mediation probe

This disposable-VM experiment evaluates one narrow `kernel cooperation`
enabler for native x86_64 hosting. It patches the pinned upstream Linux 6.12
test kernel with an opt-in synthetic syscall and kernel-mode `#PF`/`#GP`
dispatch API. A temporary module registers callbacks, recovers from controlled
faults at known instruction labels, and unregisters before unload. The guest
also verifies the synthetic syscall's arguments and return registers, then
checks the ordinary `-ENOSYS` path after the module is removed.

The patch is applied only to a disposable Linux source tree by
`tests/x86_64/build-boot-reserve-test-kernel.sh` when its optional third
argument is supplied. Existing two-argument callers keep applying only the
bounded-boot-reservation test patch. The dedicated workflow boots the kernel
under QEMU TCG and loads the test module inside that throwaway guest.

## Validation record

On 2026-12-01, the pinned Linux v6.12 archive passed its SHA-256 check; the
builder applied the bounded-reservation patch followed by the mediation patch
and built `bzImage` plus modules. The external probe module built without
warnings. `test-kernel-mediation-vm.sh` passed on QEMU 10.0.13 TCG with two
vCPUs: the loaded synthetic syscall returned the expected `RAX`/`RDX`, ordinary
`getpid` worked, controlled vectors 14 and 13 recovered at their recorded
instruction addresses, the module unregistered before unload, the syscall
returned `-ENOSYS` after unload, and the guest powered off. This is virtualized
test-kernel evidence only.

## Evidence boundary

A passing run proves that a cooperative test kernel can dispatch one synthetic
syscall and recover two controlled module faults through registered callbacks.
It does not run XNU, change CR3/GS/IDT ownership, mediate arbitrary Linux/XNU
syscalls, establish safe production fault ownership, or validate host shutdown.
It does not change the normal `fki_caps()` result or the fail-closed `xnu.ko`.
The guest poweroff is test-kernel shutdown evidence, not XNU shutdown evidence.
Intel and AMD physical-host acceptance and the ARM64 regression suite remain
separate requirements for the project goal.

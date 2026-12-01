# Disposable Linux mediation owner-token probe

This probe is built only with the pinned Linux 6.12 source and the
test-only patch in `patches/linux/x86_64/0002-lixnu-test-mediation.patch`.
The workflow boots that kernel in QEMU TCG; do not apply the patch to a host
kernel or treat its callback API as a production interface.

The kernel keeps one active owner token at a time. A claim records the current
Linux task, CPU, and monotonically increasing generation. The synthetic
syscall and controlled `#PF`/`#GP` callbacks run only when the event arrives
from that exact task on that exact CPU. Release checks the token generation
and task; stale and duplicate tokens are rejected. Closing an owner file
revokes any remaining token before the module reference can be dropped. A
non-stale cleanup failure pins the test module so its callback text cannot be
unloaded while ownership is uncertain. If initialization cannot unregister
callbacks, the module stays resident without its pass marker; the VM check
fails and the disposable guest must be discarded.

The userspace test checks invalid token versions, concurrent-owner refusal,
non-owner task and wrong-CPU dispatch refusal, same-owner dispatch, task-bound
release, stale release while a later generation is active, duplicate release,
the no-owner `-ENOSYS` fallback while the module remains loaded, active-token
revocation on file close followed by a fresh claim, ordinary `getpid`, module
unload, and the synthetic syscall's `-ENOSYS` fallback after unload. The module
separately claims/releases a token around the exact controlled `#PF` and `#GP`
fault sites.

Passing the probe demonstrates only these ownership checks in the modified
disposable kernel. It does not enter XNU, change the normal liXNU modules,
compose Linux/XNU page tables, transfer production IDT/syscall ownership,
prove recovery from arbitrary faults, or validate physical Intel/AMD PCs.

Run the end-to-end check through
`tests/x86_64/test-kernel-mediation-vm.sh` after building the pinned patched
kernel with `tests/x86_64/build-boot-reserve-test-kernel.sh`.

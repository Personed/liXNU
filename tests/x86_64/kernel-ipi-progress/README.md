# Disposable Linux IPI progress probe

This probe is built only with the pinned Linux 6.12 test kernel and the
test-only owner API from patches/linux/x86_64/0002-lixnu-test-mediation.patch.
The VM script loads lixnu_mediation_probe.ko first so the owner API is
registered, then runs this probe on a separate two-vCPU QEMU TCG guest.

One pinned Linux kthread claims the test lease on the target CPU. A second
kthread queues an asynchronous smp_call_function_single() request from the
other CPU, then waits for its callback. The target masks local interrupts for
a bounded 100 ms interval, records that the request was queued without its
callback or remote worker completing, then restores interrupts and requires
both to complete on the expected CPU. Timeouts and uncertain worker cleanup
fail the disposable guest; the test module stays pinned if a worker might still
execute its code.

This measures only the generic Linux call-function IPI path in a modified
disposable kernel under QEMU TCG. It does not trigger a TLB shootdown, establish
a service path while XNU owns the CPU, enter XNU, validate host recovery, or
prove physical Intel or AMD acceptance. The harness powers off its disposable
Linux test guest; this does not test XNU-initiated shutdown of a Tahoe guest.
The normal x86_64 runtime remains fail-closed and experimental.

Run the end-to-end check with
tests/x86_64/test-kernel-ipi-progress-vm.sh after building the pinned kernel
with tests/x86_64/build-boot-reserve-test-kernel.sh.

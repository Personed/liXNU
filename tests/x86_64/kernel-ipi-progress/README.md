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

After the call-function probe, the owner allocates a vmalloc page and both CPUs
touch it to populate their kernel translations. The remote non-owner kthread
then calls a test-only kernel wrapper for synchronous flush_tlb_kernel_range()
on that one page while the owner masks local interrupts. The probe requires the
kernel's call-function IPI send path to report that the request was emitted to
the owner CPU before starting the 100 ms masked interval. The request must stay
incomplete during that interval, then complete after Linux interrupt service
resumes. The test wrapper requires process context with local IRQs enabled and
rejects stale owner tokens, same-CPU callers, concurrent flush requests, and
ranges that are not a single aligned vmalloc page. The mapping is released only
after the remote worker stops.

This adds a generic Linux x86 TLB-range invalidation wait observation in a
modified disposable kernel under QEMU TCG. It does not edit a page table,
validate stale-mapping safety, establish service while XNU owns the CPU, enter
XNU, validate host recovery, or prove physical Intel or AMD acceptance. The
harness powers off its disposable Linux test guest; this does not test
XNU-initiated shutdown of a Tahoe guest. The normal x86_64 runtime remains
fail-closed and experimental.

Run the end-to-end check with
tests/x86_64/test-kernel-ipi-progress-vm.sh after building the pinned kernel
with tests/x86_64/build-boot-reserve-test-kernel.sh.

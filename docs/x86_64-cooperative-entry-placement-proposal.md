# Proposed x86_64 hosted entry under Linux page tables

## Decision for review

Advance the cooperative patched long-mode route to design review. Start with
a bounded boot-argument reader built with the public XNU 26.5 source. Run it
as a single synchronous call on a Linux-owned x86_64 CPU, with Linux paging,
interrupts and exception entry in place. Give it a distinct linked symbol
with an explicit return to FKI. Stop before `vstart()`. The purpose of this
slice is to establish executable placement and validate the handoff to
source-built XNU code. Starting the Tahoe kernel requires later slices and
the exact 25G342 source and build inputs.

The [entry comparison](x86_64-entry-architecture-decision.md) leaves all routes
unapproved. Protected-mode reproduction needs CPU possession and rollback
through a period without Linux paging. Jumping to `_start+0x5c` needs the host
to recreate the earlier register, descriptor and page-table state and then
accept XNU's subsequent IDT and GS changes. The proposed entry has a smaller,
explicit set of effects and can return before either of those changes.

## Address-space decision

The [25G342 OTA inventory](evidence/tahoe-intel-ota-25g342.json) gives the
embedded kernel's nonempty declared VM ranges. Their enclosing half-open
interval is `[0xffffff8000100000, 0xffffff80040e85ea)`, including both the
`__HIB` entry and embedded `__TEXT`. This interval stays within PDPT index 0
of PML4 index 511 in four-level paging. Linux v6.12 describes this part of the
address space as a hole, below its EFI and kernel text ranges. The top PML4
entry is shared with Linux mappings. A documented hole grants no ownership
and says nothing about the full BootKC, aliases or a particular kernel build.
[Linux v6.12 x86_64 memory map](https://docs.kernel.org/6.12/arch/x86/x86_64/mm.html)

For the first slice, link the independently compiled reader into the text
of an opt-in Linux ELF test module. Keep its boot inputs and result in
separate Linux-owned data mappings. The Linux module loader owns placement
and TLB invalidation. The fixture therefore requires no BootKC fixups or
fixed placement. Review the link for unintended Linux instrumentation and
XNU dependencies, and measure alias permissions and unload on the pinned
kernel. The local Debian `6.12.118+deb13-amd64` headers record
`CONFIG_STRICT_MODULE_RWX=y` and export `vmap` and `vunmap`, but their
`Module.symvers` has no `execmem_alloc`, `execmem_free`, `module_alloc`,
`set_memory_ro` or `set_memory_x`. This favors normal module text for the
reader and rules out relying on those calls from an external module on this
profile. The config and export inventory are compile-time evidence.
[Linux v6.12 executable memory allocator](https://github.com/torvalds/linux/blob/v6.12/mm/execmem.c)

Before advancing to the BootKC, inventory all outer file-backed and zero-fill
spans, fixup targets, header aliases, stack and data mappings at their final
addresses. Require a Linux-owned virtual reservation covering that exact
extent. A fixed-address candidate needs proof of exclusion against live
Linux mappings for the duration of the lease. A relocated candidate needs
proof that the selected slide is representable and preserves the XNU
address relations and every embedded/outer fixup target. Neither property
follows from testing the independently linked reader. If BootKC placement
requires an unavailable allocation interface, review a small in-tree Linux
provider with an explicit reservation and cleanup contract. Require a
conflicting-mapping negative for fixed placement.

### Active Linux root observation

The accepted Intel 25G342 OTA BootKC segment plan has a page-rounded span
of `0x4078000` bytes starting at VM `0xffffff8000100000` before sliding.
The VM probe checks that exact span at slides zero, `0x02000000`, and
`0x06000000`. All three placements are in PML4 slot 511 and PDPT slot 0
under four-level paging. The probe reads the active kernel CR3 and requires
the entire PDPT entry to be zero. It also checks that the slot containing
the Linux `schedule()` text is present in the same PDPT. The probe holds
CPU affinity across the observation.

Both local Debian `6.12.118+deb13-amd64` guests reported the slot empty
and the Linux text control present, unloaded the module, and powered off.
The Haswell-v1 TCG serial log has SHA-256
`bd9060d8776eb86b80aaa995ce21ef9d942d4ab83ceffb86e91c7f6e286d4219`.
The Ryzen 5 4600G nested KVM log has SHA-256
`0c3a378a46a4623dc12f784d320dce5dc683ad609a8cb503090970e89e4e62ee`.

```sh
bash tests/x86_64/bootkc-va-window/test-vm.sh \
  "$KDIR" "$KERNEL_IMAGE" "$BUSYBOX_STATIC" tcg-intel intel.log
bash tests/x86_64/bootkc-va-window/test-vm.sh \
  "$KDIR" "$KERNEL_IMAGE" "$BUSYBOX_STATIC" kvm-amd amd.log
```

These checks read the current kernel view. The required reservation would
need a Linux-owned way to exclude competing allocations and keep the
mapping in place for the lease. On the pinned Debian 6.12.118 headers,
`vmap`, `vunmap`, `vmap_pfn`, and `free_vm_area` are exported.
`__get_vm_area_caller`, which accepts explicit start and end bounds
upstream, is absent from the module export table. An in-tree provider for a
fixed aperture would need to establish that ownership before installing
any mappings. [Linux v6.12 vmalloc implementation](https://github.com/torvalds/linux/blob/v6.12/mm/vmalloc.c)

### Local Linux module text measurement

An out-of-tree Linux test module on Debian `6.12.118+deb13-amd64`
(`CONFIG_STRICT_MODULE_RWX=y`) located the backing page of a function in its
normal ELF text with `vmalloc_to_page()`. It found the Linux direct-map
address with `page_address()`, verified the same backing page with
`virt_to_page()`, and read both leaf permissions with `lookup_address()`
from its module init function. Both VMs used QEMU 10.0.13, 2 vCPUs, 1 GiB RAM
and four-level paging.

| Local QEMU profile | Module text leaf | Direct-map leaf | Exit |
| --- | --- | --- | --- |
| TCG, Haswell-v1 | 4 KiB, RO, executable | 4 KiB, RO, NX | Module unloaded, guest powered off, QEMU exited |
| Nested KVM, host Ryzen 5 4600G | 4 KiB, RO, executable | 4 KiB, RO, NX | Module unloaded, guest powered off, QEMU exited |

The serial logs reached `LIXNU_MODULE_PERMISSIONS_UNLOADED` and
`reboot: Power down`. Their SHA-256 digests are
`f6169c886c14a8699e906be9b8afb36f18ca04e61dc43193141525e760fe89f3` for TCG
and `a70f2072a59440595ada9badf4c0659929f936edc2a3a843a8129e2210e99016` for
KVM. Both logs are retained locally. This records two leaf permissions for
one backing page in each guest. The proposed reader was absent. The results
leave other aliases, effective permission enforcement, and the reader's
eventual execution and cleanup to be verified.

## First call and return

Use the x86_64 kernel calling convention for a separate assembly adapter.
The adapter receives a Linux virtual pointer to a bounded handoff descriptor
in RDI and returns a status to the same Linux task in EAX. Keep the physical
boot-argument address and its length as distinct fields from its host view.
Bind that view to the owned backing and lease generation. The entry checks
only the descriptor span and boot-argument revision, version and extent,
then returns. It cannot follow an unvalidated embedded pointer. The reader
may write its result only to a fixed, validated result object. Require
source and linked-artifact review of every reachable instruction and data
reference, including compiler-inserted prologues, stack protection and
instrumentation.

Linux retains the current task stack, CR0/CR3/CR4/EFER, IDTR/GDTR/TSS, FS/GS
bases, IRQ delivery, syscall entry and XSAVE ownership throughout the call.
The adapter must establish the ABI stack alignment and preserve the Linux
callee-saved registers and flags required by the boundary. Keep the call
bounded and pinned for the first experiment, with Linux's normal interrupt
and exception mappings available. Capture the control state before and
after under equivalent Linux conditions. The existing fault probes establish
separate recovery evidence and cannot authorize foreign execution or
general fault recovery. Review the response to any unexpected synchronous
fault before permitting a real source-built call.

The existing BSP startup performs the protected-mode transition, sets up
the low and high stacks, initializes the canary, and reaches `vstart()`,
where XNU installs its early IDT and writes its early GS sentinel. The
reader must have no path to these operations or to pmap setup. Later
patches must replace each such effect with an explicit Linux-mediated
operation or prove that it is unnecessary for the hosted path. This
includes early physical allocation, the physmap, XNU per-CPU access,
interrupt delivery and user syscall routing.
[Source-pinned BSP effects](x86_64-entry-abi-source-pin.md)

## Acceptance for the proposed first slice

1. Review the exact source revision, linker output, entry symbol, bounded
   descriptor layout, Linux allocation API and cleanup sequence. Give
   the fixture an explicit test-only build identity. Reject wrong
   architecture, stale generation, out-of-range pointers and unsupported
   boot-argument revisions before invocation.
2. Prove that the text has no writable alias during execution, guard
   pages remain inaccessible, and the data and result cannot escape their
   owned extents. Include a negative with a byte differing from the
   recorded text digest.
3. Run once each on separate Intel and AMD disposable QEMU profiles.
   Require the entry's result, same-task Linux return, control-state
   validation, a Linux syscall on the same vCPU and clean guest shutdown.
   Remove the execution mappings and complete Linux TLB cleanup before
   scrubbing and releasing the matching generation. A missing return
   or unverifiable cleanup invalidates the run and requires quarantine.

This proposal requests review of the address-space choice and the first
call's scope. The [control and memory gates](x86_64-entry-strategy-control-memory-contract.md)
remain the prerequisites for implementation. The production x86 modules
continue to refuse execution. The final acceptance target remains Tahoe
26.7.3 build 25G342 with a native boot and shutdown on physical Intel and AMD.

# Owned physical memory in the x86 idle page tables

The experimental patch in
[`scripts/x86_64/experimental-owned-pmap.patch`](../scripts/x86_64/experimental-owned-pmap.patch)
targets public XNU commit `ac9718fb1af618d5ce8678d0dc6e8a58f252216f`. Its
guard is `XNU_LINUX_HOSTED_PMAP`. Any future build that defines it must use
the non-KASAN bootstrap and a loader that supplies version 2 revision 0
`boot_args`. The ordinary source build leaves the patch unapplied. To build
the experimental variant on the pinned macOS toolchain, use a separate empty
build directory:

```sh
XNU_X86_BUILD_DIR=/tmp/xnu-hosted-pmap XNU_X86_HOSTED_PMAP=1 \
  scripts/x86_64/build-xnu-kernel.sh
```

The manifest records the variant and patch digest. This compile result is
separate from the page-table audit and native boot validation.

The loader supplies the bounds of one Linux-owned physical reservation in
`bootMemStart` and `bootMemSize`. The entire range consists of 2 MiB
leaves below 4 GiB. The loader must hold it until final XNU shutdown and
place the image, boot arguments, EFI map and ADT entirely below the initial
page-rounded `physfree`, computed from `kaddr + ksize`. The guard checks
that prefix before the first bootstrap allocation. The advertised physical memory must be nonzero
and within `K64_MAXMEM`. The loader must validate the EFI allocator boundary and the
initial `BootPTD` separately. The patch checks these addresses at the
start of `vstart()`, before the page table allocator runs.

The hosted variant skips `pal_serial_init()` in `vstart()` and makes later
calls to it report that no UART is available. The pinned routine reads
platform boot arguments before they are initialized and probes physical UART
addresses that the owned bootstrap tables do not map. Hosted console output
needs a separate host-owned transport. This variant does not register the
serial KDP transport until a host-owned debugger transport is available.

`early_random()` needs boot entropy before `Idle_PTs_init()` installs the
idle root. The hosted loader must put 256 fresh bytes from the initialized
Linux RNG in `/chosen/random-seed` in a writable ADT. The pinned XNU reader
copies and clears these bytes. The four hosted seed blocks come from the
ADT, and the mixer uses a zeroed supplemental buffer. This avoids the
native RDSEED/RDRAND feature lookup during this step. The standard x86
build keeps the 64-byte EFI request and its existing feature lookup.
The later CPUID initialization and timer mediation require separate work.
[`prng_random.c`](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/prng/prng_random.c)

`ALLOCPAGES()` refuses writes outside the reservation or allocations
that would leave the next free pointer at 4 GiB. The initial kernel alias
starts at the reservation's physical base and stops at the end of the
fixed page table allocations. The physmap leaves all 2 MiB entries outside
the reservation absent while preserving physical offsets. The `__HIB`
double map must fit inside the same reservation and its L2 table.
`physmap_enclosed()` and `PHYSMAP_PTOV_check()` reject starting addresses
outside the reservation. The physical read, write and debugger-copy paths
also validate their entire ranges before access, including before creating
the debugger's physical window. Physical zero, copy and callback operations
validate their spans as well. The physical copyio path checks the entire
physical span before calling its copyout shim or mapping it; `copypv`
validates the complete request before copying any page. Physical cache flushes validate the full range or page and the cache-line
size before flushing. Read-only zone writes validate the full physical span;
the upstream assumption that the zone element has a contiguous physical backing
remains a separate requirement. The development text-corruption helper also
checks both bytes before writing. Other multi-byte callers still need a complete-range
audit.

After installing `IdlePML4`, hosted `vstart()` skips `cpc_early_init()`.
The pinned routine uses the Intel CPUID path before it can register the
native core performance-counter interrupt handler. Skipping it leaves that
CPC provider disabled on hosted builds. The standard path retains its
`CONFIG_CPU_COUNTERS` and `-nomt_core` checks. CPU initialization after this
point still needs descriptor, syscall and timer mediation.
[`cpc_x86_64.c`](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/x86_64/cpc_x86_64.c#L351-L374)

The remaining integration gate is to build this variant and inspect the
actual `IdlePML4` tree before loading it. Verify the virtual addresses
used by entry, boot metadata, stacks, and the return path. Platform work
must also supply owned ACPI data and a policy for EFI services, AP startup,
console and device access. An early panic is a failed boot and still
requires a working host recovery path.

The CI test applies and reverses the patch against the pinned source
files, checks their digests, and compiles fixtures against the applied
range helper. The userspace harness builds v2/rev0 boot arguments and the
two EFI descriptors with the Linux preflight helpers, then checks their
layout against the pinned XNU `boot.h`. It verifies an initial `BootPTD`
snapshot and runs the extracted hosted boot-memory guard. A revision 1
record with KC headers must fail this guard before any table allocation.

From the same synthetic 64 MiB reservation, the extracted
`Idle_PTs_init()` and its helpers allocate 517 pages. The test checks
that conventional EFI memory starts at the end of those allocations,
with boot arguments, the EFI map, the ADT and the synthetic `__HIB` bytes
preserved. It checks the complete generated `IdlePML4` against the
declared kernel alias, 2 MiB physmap and `__HIB` mappings, then verifies
refusal of an undeclared low alias. The harness also exercises the
reservation and table capacity limits.

The pinned `start.s` uses the `KERNEL_BASE` alias for the startup stack
and the `vstart` call target. The fixture models the high continuation and the four-page
non-KASAN startup stack in `__HIB,__data`. It requires executable text,
a writable stack and ADT, and readable boot arguments and EFI map at the
same supervisor VAs with the same physical backing. It checks `BootPTD`
before running `Idle_PTs_init()` and `IdlePML4` after the simulated CR3 load.
It verifies that a missing, remapped or read-only stack page, or an NX
text page, fails the check in the generated idle root.
[`start.s`](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/x86_64/start.s#L222-L232)

The table harness uses a low-memory identity adapter, a deterministic
entropy value, and stubs for CR3 and IDT operations. A separate fixture
compiles the pinned `SecureDT` reader and runs the full hosted seed
initialization with the cryptographic calls stubbed. It checks all four
seed blocks, the zeroed supplemental inputs, the cleanup bounds and refusal
on reuse. The standard fixture also runs the full initialization with
emulated RDRAND, checking the 64-byte request, feature lookup and cleanup
of all three scratch buffers. Loader input, ownership transfer, register
state, XNU entry, return, shutdown and Linux recovery require runtime evidence.

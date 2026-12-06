# BootKC virtual reservation on the disposable Linux test kernel

The optional Linux 6.12 patch
[`0010-lixnu-bootkc-va-reservation.patch`](../patches/linux/x86_64/0010-lixnu-bootkc-va-reservation.patch)
claims the fixed virtual interval
`[0xffffff8002100000, 0xffffff8006178000)` plus one trailing guard page.
This is the page-rounded outer segment span of the Intel Tahoe 25G342 OTA
BootKC at slide `0x02000000`. The existing boot-time physical lease is a
separate resource.

The kernel accepts one `lixnu_bootkc_va=1` command-line argument. With
four-level paging, it checks for existing mappings, reserves the exact
address interval in the Linux vmap allocator and confirms a nested range
cannot be allocated. It temporarily maps one Linux scratch page into the
reserved interval, checks its physical backing and RW/NX permissions,
reads a canary, then unmaps and frees the scratch page. The address
reservation persists and both the scratch VA and guard are unmapped.

Build with the pinned upstream source and the existing disposable-kernel
builder. The VM harness tests an enabled boot, an absent option, a duplicate
option, and an invalid option. Host QEMU must expose the named virtual CPU
profile. Use `kvm-amd` for local AMD KVM when available.

```sh
bash tests/x86_64/build-boot-reserve-test-kernel.sh "$LINUX_6_12" "$BUILD" \
  patches/linux/x86_64/0010-lixnu-bootkc-va-reservation.patch
bash tests/x86_64/test-bootkc-va-reservation-vm.sh \
  "$BUILD/arch/x86/boot/bzImage" "$BUSYBOX_STATIC" tcg-intel "$LOGS"
bash tests/x86_64/test-bootkc-va-reservation-vm.sh \
  "$BUILD/arch/x86/boot/bzImage" "$BUSYBOX_STATIC" tcg-amd "$LOGS"
```

The local `6.12.0-lixnutest` build passed all four boots per profile on
QEMU 10.0.13. The positive cases retained one 67,604,480-byte reservation
through guest init, including the guard. Every guest powered off normally.

| Profile | Positive serial log SHA-256 |
| --- | --- |
| Haswell-v1 TCG | `c72746eabd775797701e0e5b74bb956cce3b213a4d45e7dc2247815cb4613c3d` |
| EPYC-v1 TCG | `fc7b98b4ccaff57ba3ca9618ed1869578f2044e2b13dc942e70262aa02b95132` |
| Ryzen 5 4600G nested KVM | `3da676618848b08cfe5872d659c054cecd49be8ae210defde6ad165775d04fae` |

The existing physical reservation and lease VM suite also passed on the
same built kernel with the virtual reservation option absent.

## Stage the exact Intel OTA BootKC in the fixed window

The follow-up `0011-lixnu-bootkc-stage-fixed-va.patch` binds the virtual
reservation to the existing 128 MiB physical lease. Prepare the stage
image from the verified Intel 25G342 BootKC and its OTA inventory. The
firmware input is the planner's pre-rebase image.

```sh
python3 tools/dev/x86_64/plan-bootkc-stage.py "$OTA_INVENTORY" \
  --bootkc "$BOOTKC" --staged-image "$STAGED_BOOTKC" \
  --slide 0x02000000 --reservation-pa 0x02000000 --reservation-bytes 0x05000000
bash tests/x86_64/build-boot-reserve-test-kernel.sh "$LINUX_6_12" "$BUILD" \
  patches/linux/x86_64/0010-lixnu-bootkc-va-reservation.patch \
  patches/linux/x86_64/0011-lixnu-bootkc-stage-fixed-va.patch \
  patches/linux/x86_64/0012-lixnu-bootkc-live-rebases.patch \
  patches/linux/x86_64/0013-lixnu-bootkc-live-segment-permissions.patch \
  patches/linux/x86_64/0014-lixnu-bootkc-live-handoff-data.patch \
  patches/linux/x86_64/0015-lixnu-bootkc-cooperative-reader.patch \
  patches/linux/x86_64/0016-lixnu-bootkc-live-platform-tables.patch \
  patches/linux/x86_64/0017-lixnu-bootkc-live-metadata-alias.patch \
  patches/linux/x86_64/0018-lixnu-bootkc-live-xnu-efi.patch \
  patches/linux/x86_64/0019-lixnu-bootkc-vstart-prefix.patch \
  patches/linux/x86_64/0020-lixnu-bootkc-adjust-macho.patch \
  patches/linux/x86_64/0021-lixnu-bootkc-initial-tables.patch \
  patches/linux/x86_64/0022-lixnu-bootkc-physmap.patch \
  patches/linux/x86_64/0023-lixnu-bootkc-live-cr3.patch \
  patches/linux/x86_64/0024-lixnu-bootkc-resume-vstart.patch \
  patches/linux/x86_64/0025-lixnu-bootkc-activate-cpu.patch \
  patches/linux/x86_64/0026-lixnu-bootkc-syscall-msrs.patch \
  patches/linux/x86_64/0027-lixnu-bootkc-i386-init-entry.patch \
  patches/linux/x86_64/0028-lixnu-bootkc-tunable-argument.patch
bash tests/x86_64/test-bootkc-stage-fixed-va-vm.sh \
  "$BUILD/arch/x86/boot/bzImage" "$BUSYBOX_STATIC" "$STAGED_BOOTKC" tcg-intel "$LOGS"
bash tests/x86_64/test-bootkc-stage-fixed-va-vm.sh \
  "$BUILD/arch/x86/boot/bzImage" "$BUSYBOX_STATIC" "$STAGED_BOOTKC" kvm-amd "$LOGS"
```

The guest enables the staging check with `lixnu_bootkc_stage=1`. The
kernel verifies input length and digest before acquiring the physical
lease. Under that generation it validates the reservation, maps the
entire staging image as supervisor RW/NX, checks each leaf and its
physical page, and verifies the digest through the fixed virtual address.
The `0012-lixnu-bootkc-live-rebases.patch` applies the primary format-11
rebases through that mapping. The decoder reads chain metadata and
encoded words from the immutable input. It checks each destination's
declared protections, original word and bounds before writing, then
requires the offline rehearsal's full-image digest. This step runs
with the staged pages still RW/NX.

The `0013-lixnu-bootkc-live-segment-permissions.patch` enforces the
page-rounded outer Mach-O protections after rebasing. For this exact
image, the outer `__HIB` is declared RWX. The embedded kernel's
`__HIB.__text` occupies the first five pages, which the test makes RX.
The remaining `__HIB` pages stay RW/NX. The test removes three gaps in the
outer segment coverage. It makes all executable candidates and their
known direct-map aliases read-only before clearing NX on the fixed
image mapping. It checks the final fixed and direct-map permissions
page by page.

The kernel unmaps the image, checks the window and guard are empty,
restores direct-map write access, and
scrubs the whole physical lease before releasing the generation. Failed
cleanup retains the lease. The harness also exercises digest mismatch and
a missing physical lease.

The local Haswell-v1 TCG and Ryzen 5 4600G nested KVM guests each
mapped 16,504 pages, applied 401,600 rebases, matched SHA-256
`444b1777b3d97e565172c4a46241edee29d493e1b45f1d8fa0954462c0ca02ae`
and verified 8,660 RX, 3,747 RO/NX, 4,094 RW/NX pages and 3 absent
pages. Both validated the bootstrap data, released generation 1 after
cleanup and powered off. The three negative cases continued to Linux
init without an image mapping. The positive serial log digests are
`34343054204c40d9d763e1b7e284b23d15fe18b2344dca886e68fd9f8c521d8d` for TCG
and `4c8e12e44ea51b90817ccb4cf34478c4f8694d01035ff63428869a81a17135a6` for
nested KVM.

The `0014-lixnu-bootkc-live-handoff-data.patch` requires the physical
lease to start at `0x02000000` for the fixed image mapping. It places the
BootKC 1 MiB into the lease, so its physical address `0x02100000`
matches the fixed VA minus XNU's bootstrap high alias. It refuses a
different physical placement before writing the lease. The Linux
builder links the project's source-pinned boot arguments, layout and
EFI-map helpers into the disposable kernel for this check.

The first three pages of the lease hold public-XNU version 2,
revision 1 `boot_args`, the two-descriptor owned EFI map, and a minimal
Apple Device Tree root. The EFI map marks the metadata, staged image
and public-source bootstrap budget reserved. Conventional memory
starts at `0x0637b000` and ends at the end of the lease. The positive
test checks those addresses and the tree's structural validity. The
negative tests cover the absent lease, a different physical placement,
and corrupt firmware.

The test executes no BootKC instructions. Complete platform data,
the cooperative XNU entry, and permission transitions during bootstrap
remain unverified.

## Call the bounded cooperative reader

The `0015-lixnu-bootkc-cooperative-reader.patch` links the reader from
the public XNU 26.5 `boot.h` into Linux text. The kernel builder verifies
the Apple header digest and ABI before compiling. The adapter runs while
the physical lease and sealed BootKC mapping are active. It matches the
host pointer, physical start, extent, and generation to the lease, then
requires read-only text and argument pages. The argument page and the
known Linux direct-map alias of the reader both retain NX.

The adapter compares CR0, CR3, CR4, EFER, IDTR, GDTR, TR, FS and GS
bases, IF and DF, CPU and task across the call. It exercises refusal for
a stale generation, a shortened view, and a substituted physical
address. After the call the kernel unmaps the BootKC and restores the
argument page before scrubbing the lease. Guest init then runs a Linux
syscall pinned to the recorded vCPU. The call site points to the linked
reader. The BootKC's entry remains uncalled.

The linked reader was 48 bytes on the local pinned Linux build. Both
the Haswell-v1 TCG and Ryzen 5 4600G nested KVM guests returned to Linux
on vCPU 1 with the observed state unchanged, executed the follow-up
syscall there, and powered off. The positive serial log digests are
`3c0b10005ba3b6ebbe34aba9219e941ed18a3ef5b2bb4f378daf7192f8af12a7` for TCG
and `a934e43657e328372362f97f068400d662ed43edb8d0b4c8451b1281ee13792c` for
nested KVM. The three negative boots also passed in each profile.

## Describe guest ACPI topology through EFI

The `0016-lixnu-bootkc-live-platform-tables.patch` sets
`boot_args.efiSystemTable` to the lease-owned EFI64 table at
`0x02003000`. It adds one ACPI 2 GUID entry and an owned RSDP, RSDT and
XSDT. Both ACPI root tables point to the validated copy of the running
guest's MADT at `0x02004000`. The adapter follows the physical table
addresses within the lease, verifies the EFI CRC and ACPI checksums,
and counts enabled CPUs in the copied MADT. The harness expects two
enabled CPUs for each tested QEMU profile.

The table has no runtime or boot-service pointers. The MADT records APIC
topology and addresses. This fixture grants no access to the described
controllers and supplies no FADT, DSDT or AML. [Public XNU EFI and ACPI lookup](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/i386/AT386/model_dep.c#L1795-L1906)

Both local QEMU guests verified the EFI CRC, the ACPI checksums and two
enabled CPUs through the copied MADT, then completed the cooperative
reader, cleanup and normal shutdown. Positive serial log SHA-256:
`1b44f93353479ee6e6c78bff8448b56f855a0659b7ebeb3929dc0c05cbe24f68` for
Haswell TCG and
`359b12ce4bc1c16c99ae2174d2da5fbef713a52bb8c5edd32199cf56c34c6c71` for
Ryzen nested KVM. This initial validator reads the tables through
Linux's direct map.

## Map the owned metadata at the bootstrap high alias

The `0017-lixnu-bootkc-live-metadata-alias.patch` allocates a second
Linux vmap area at `0xffffff8002000000` while the physical lease is
held. It maps only the five pages containing `boot_args`, the EFI
memory map, the Apple Device Tree, the EFI/ACPI roots and the copied
MADT. The following page is an unmapped guard. The mapping uses
the address translation in the public x86 `ml_static_ptovirt()`.
[Public XNU address translation](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/i386/machine_routines.c#L122-L130)

The test verifies the EFI memory map, ADT and EFI/ACPI pointers and
checksums through the high alias. It passes that same read-only,
non-executable argument page to the bounded reader. The Linux direct
alias of the argument page is also read-only during the call. After
the reader returns, the test removes both the metadata and BootKC
mappings before restoring write access and scrubbing the lease.

Both local guests reported five verified pages and an absent guard,
then called the reader using `0xffffff8002000000`. The same-vCPU Linux
syscall and normal shutdown passed after teardown. The positive serial
log SHA-256 values are
`4bff269a39d0ab29d590021ac1b8f48d2d3c68c5f203aab84d2acd8a8e925e7f` for
Haswell TCG and
`007eb9685685c948ea5af9c41a00948856a1243f63406fef7b3ffcb2231427b9` for
Ryzen nested KVM. This exercises `ml_static_ptovirt()`'s address relation
with a Linux-owned mapping.

## Run the public XNU EFI consumers

The `0018-lixnu-bootkc-live-xnu-efi.patch` links the EFI initialization
and ACPI RSDP lookup from public XNU 26.5 into the disposable Linux
kernel. The builder checks the full `model_dep.c` and `efi.h` digests
before extracting the function bodies verbatim. The adapter supplies
the lease-backed high address for static and physmap translations, the
EFI CRC32 primitive, and test-local EFI state. Any runtime mapping request
fails the test, and the mapping adapter grants no such request.
[Public XNU EFI initialization](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/i386/AT386/model_dep.c#L353-L479)

Both VM profiles found the RSDP at `0x02003090` with physical and
high-virtual EFI table pointers. XNU returned no RSDP on a missing
GUID or bad CRC, and initialization did not publish the bad table.
The adapter restores the input tables and clears the test-local state
before Linux checks CPU state on the same vCPU. Both positive boots
released the scrubbed lease, ran the Linux syscall and powered off.
The six negative boots for staging also passed. Positive serial log
SHA-256 values are
`c96c4df03eb3a1ea91679ef1dcc4987320c098438828aff4536f652fa92d6e25`
for Haswell TCG and
`577b86cd3fde91ef588a025101330eab079d085c37237b35ddbefb0a203b8c97`
for Ryzen nested KVM.

## Execute the firmware lookup from the 25G342 BootKC

After verifying and sealing the exact staged image, the probe calls
`ml_static_ptovirt` at `0xffffff80024cd340` and `efi_get_rsdp_physaddr`
at `0xffffff80024dd4c0`. These are the slid addresses from the embedded
x86_64 Mach-O symbol table (UUID `28267fd5-3e1e-3686-8a1c-e73e2466fcfb`).
The audited lookup calls the collection's own CRC32 and GUID comparison
code. The probe checks the code and data page permissions before
calling the binary. It refuses Linux builds with kernel IBT or CFI
enabled because this call site has no compatible landing contract.

The probe saves the collection's `PE_state.bootArgs` slot and
`physmap_base` and `physmap_max` values, then points them at the
checked metadata view. Both implementations must agree on the RSDP
for physical and virtual EFI pointers and return zero on a missing
GUID or bad CRC. The probe restores all three slots and the EFI fixture.
Linux checks the full relocated image digest through the direct map
before unmapping and scrubbing. This includes the three gaps omitted
from the fixed virtual mapping.

Haswell-v1 TCG and Ryzen 5 4600G nested KVM both returned to Linux on
the same vCPU, matched the relocated image digest and powered off.
Positive serial log SHA-256 values are
`2f27dcc3334b011265c40d6ca3b846fa36be4ea99f85f5158bdd0ba36bb7c799`
for Haswell TCG and
`c33aff928a6bb9df54a81416b7baaac201495fa3c212895747ce7d2f14641a36`
for Ryzen nested KVM.

## Execute the 25G342 BSP prefix at vstart

The initial `0019-lixnu-bootkc-vstart-prefix.patch` run used a cooperative return at
the BSP branch's first `LIDT` at `0xffffff80024c6a16`, after verifying the
full rebased digest and before making the leased copy executable. The
return unwinds the audited stack frame. The unchanged code at
`vstart` (`0xffffff80024c6990`) accepts the nonzero physical argument
`0x02000000` and calls the collection's descriptor converter. The
probe checks all 32 formatted IDT descriptors against the original
handler addresses and attributes, then restores the table bytes.

Both VMs returned before the hardware IDT load and the subsequent
`IA32_GS_BASE` write. The Linux state comparison and same-vCPU syscall
passed. Once the executable alias was removed, the probe restored the
original instruction bytes through the writable direct alias and
matched the entire rebased digest before scrubbing. All six negative
boots completed without reaching the checkpoint. Positive serial log
SHA-256 values are
`158b08e9f23eadd4ad48e3f84d780fedc6b263012621988132fbb637ab787c41`
for Haswell TCG and
`d38c430010045a2b948411b5720be3a384b2d5d1c69d9e2fb052474c11fccc0c`
for Ryzen nested KVM.

## Register the primary kernel collection

The extended `vstart` probe replaces the first BSP `LIDT` and
`IA32_GS_BASE` write with a translation of the physical boot argument
to its existing Linux-managed high alias. It also skips the call to
`serial_init`, which can access hardware. These edits apply to the
digest-verified disposable copy before sealing its executable pages.
Linux retains its interrupt table, GS base, console and page tables.

The original instructions store the boot-argument pointer, compute
`physfree` at `0x06178000` and call `PE_set_kc_header`. The latter
scans the original outer Mach-O commands to record the minimum segment
address plus the slide. The probe returns immediately after that call.
It checks that XNU registered header `0xffffff8002200000`, base
`0xffffff8002100000` and slide `0x02000000`, then restores the changed
XNU slots and the 32 IDT entries. Once the executable alias is gone,
it restores all four text edits and verifies the whole relocated image.

Haswell-v1 TCG and Ryzen 5 4600G nested KVM both reached the return
after `PE_set_kc_header`, passed the Linux same-vCPU return check
and powered off. The positive serial log SHA-256 values are
`dcea8a6c281b3250a9de91ebfbc9a19a3e39c81b85c0ff35574f2c53711b7ff0`
for Haswell TCG and
`2efc836e61778bcb5d170bddcd9bf260fa9fbe0c05285db2406569de0e894ed4`
for Ryzen nested KVM.

## Apply the Mach-O address adjustments

The `0020-lixnu-bootkc-adjust-macho.patch` profile takes the original
`vstart` address-adjustment path immediately after primary collection
registration. Its branch bypasses the chained-fixup walk because
Linux already verified all 401,600 primary rebases on the staged
image. The probe lets the XNU routine update the outer and member
headers and the member symbol tables, then returns before
`PE_init_platform`.

The permission pass makes the outer load commands, the headers of
204 members, and the audited member symbol-table span writable and
non-executable. The total is 1,220 pages. All other page classes and
guard gaps are checked against the sealed layout. The modified
collection reports a highest non-`__LINKEDIT` address of
`0xffffff8005401000`.

An independent userspace replay first verified the rebased digest,
then adjusted 259,681 fields by the slide: 204 fileset addresses,
1,451 segment addresses, 2,181 section addresses and 255,845 symbol
values. The full expected adjusted SHA-256 is
`111e35b9f8482def8a685ae0bf88eeb70ad01ec9b7990b61f50579dce947ee2f`.
The VM probe restores the temporary code and saved XNU globals,
checks that digest, then scrubs the image. The digest covers the
relocated chain words as well as the adjusted addresses.

Haswell-v1 TCG and Ryzen 5 4600G nested KVM both matched the adjusted
digest, passed the same-vCPU Linux return check and powered off.
Positive serial log SHA-256 values are
`4f19df0afaa1d75a92bbb54496ce3be6a03e165de09205387e1cb52408ab6d3c`
for Haswell TCG and
`71f7ac60ea42c2df688507c7f2b1efc0508234a6f169f39c1ba4c35571ae649d`
for Ryzen nested KVM.

## Initialize the platform and build the initial page tables

The `0021-lixnu-bootkc-initial-tables.patch` calls the original
`PE_init_platform(FALSE, boot_args)` from `vstart`. The probe verifies
the published ADT bounds and asks the BootKC to look up the root node
and read its `name` property. The Linux mapping allows writes to the
single extra XNU data page containing the ADT bounds and keeps it NX.

The fixed virtual reservation now also covers the 506 leased
pages at physical `0x06178000` through `0x06371fff`, followed by an
unmapped guard. The test maps them RW/NX and fills them with a nonzero
pattern. A small trampoline translates the physical argument to the
lease alias for the four original early zeroing calls. The original
XNU loops fill the tables. The probe checks all 25,458 present leaf
entries, the page-directory links, the four PDPT entries, the high
PML4 entry and zeroes in every unused entry. The next free physical
address is `0x06372000`. The existing handoff still reserves through
`0x0637b000` for the remaining platform bootstrap.

The return runs before XNU creates its randomized physical-memory map
and before it writes CR3. The probe restores the platform globals
and the test code, verifies the adjusted BootKC digest, removes the
aliases and scrubs the lease. Both VM profiles also passed the
same-vCPU Linux syscall and clean shutdown checks. Positive serial
log SHA-256 values are
`ac56c779122324a07544b8ace47a906a9f6c648a3afa7703f6ea17a114673e65`
for Haswell TCG and
`db32f95295a990a75ad86c2f6d1400e96351040c172ac8b2c5fe1c2102ccc9f5`
for Ryzen nested KVM.

## Build the randomized physmap and hibernation alias

The `0022-lixnu-bootkc-physmap.patch` profile extends the writable,
non-executable page-table reserve to 515 pages and verifies the
original XNU physmap construction through the point just before
`mov %rax,%cr3`. The test supplies two seed bytes from Linux in place
of the Apple early random provider. The original instructions choose
the slot offsets and fill the five page directories with 2 MiB
non-executable leaves covering 5 GiB. These are entries in an inactive
root. The test does not read or write the physical RAM described by
those leaves.

The hosted path adjusts the unslid absolute HIB handler pointers before
the native code redirects them into its separate hibernation alias.
The probe checks the native output, the execute/read-only HIB text
pages, the writable NX HIB data, both physmap bounds and all intermediate
links. It restores the temporary HIB edits and tests the whole adjusted
BootKC digest before scrubbing the lease.

The Haswell TCG and Ryzen nested KVM runs selected different
physmap and HIB bases. Both matched the adjusted BootKC digest,
returned to Linux on the same vCPU and powered off. Positive serial
log SHA-256 values are
`4290a68299a20811719ef07a420a7ddad704cf5cd11c53be1eb60279038f06eb`
for Haswell TCG and
`0613c0b19a64e8b6f2e6e857109b9862978e3cd97620ff0b23846176fda45760`
for Ryzen nested KVM.

## Load the verified XNU root and return to Linux

The `0023-lixnu-bootkc-live-cr3.patch` profile loads the live XNU
PML4 at physical `0x06371000` using assembly after the complete
root has passed validation. It inherits nonconflicting Linux PML4
entries and Linux PDPT entries outside slot zero of the shared kernel
PML4 entry. The bridge requires those entries to be vacant in the XNU
tables and checks that the Linux stack, descriptor tables, CPU entry
area, GS base and sample instructions remain reachable. This profile
uses four-level paging with PCID and the NMI watchdog disabled.

With maskable interrupts disabled, the assembly reads back the
active XNU CR3 and reads the boot arguments and HIB bytes through
addresses that are absent from Linux's root. It then reads one page
beyond the HIB mapping. Linux handles that page fault through its
exception table while the XNU root is active. The sample records CR2
and the still-active root, restores Linux CR3 before publishing its
observations, and the caller restores Linux CR2 and removes the
inherited slots. The digest and same-vCPU syscall checks still apply.

Both local VM profiles passed the live switch, exception fixup and
return. The positive serial log SHA-256 values are
`71402213bcb5dd904662341d51862972e7d5a8316d31efb01d6a3ddfaac9fe75`
for Haswell TCG and
`7d789a4bf12e910c8464da2d3a4552f1cd1438e93d4a49885229658a0765839a`
for Ryzen nested KVM.

## Resume the original vstart tail under XNU paging

The `0024-lixnu-bootkc-resume-vstart.patch` profile splits the
preparation and resume passes. The first pass saves the physmap bounds
through a checkpoint while Linux still owns CR3. After verifying the
root and the Linux exception bridge, the second pass enters the
original instructions at `0xffffff80024c7581`. The native
`mov %rax,%cr3` loads the live XNU root, and XNU continues running
under the bridged XNU mappings.

The disposable boot arguments select the existing `-nomt_core` path,
which makes `cpc_early_init` return without configuring CPC. The
subsequent native store sets `first_avail` to `0x0637b000`. The initial
checkpoint returned at `0xffffff80024c759c`, before the first read of
the bootstrap CPU data pointer. The bridge reads back the still-active
XNU root and restores Linux CR3. The test restores `first_avail` and the
temporary text edits before checking the whole BootKC digest.

Both local VM profiles reached the return, observed the expected
`first_avail` and passed the subsequent same-vCPU Linux syscall and
shutdown. The positive serial log SHA-256 values are
`bc2eca62ac6a4f23fe9173d6b5ca74ca989296793423519c8b57f76ac72d4d52`
for Haswell TCG and
`5bf895166590585ae1362700e93ce89a3fe3067bcd2d0d1d848047767adb8559`
for Ryzen nested KVM.

### Initialize the bootstrap CPU descriptors

The profile now continues through the original `cpu_desc_init` call
and returns at `0xffffff80024c75d2`, just before `cpu_desc_load`. The
probe checks both staged bootstrap CPU pointers against the expected
unslid address and adds the 32 MiB slide for this call. It verifies the
HIB alias bounds and snapshots the BSP branch's writes before entering
the XNU root.

The test verifies all 256 IDT gates against their expanded inputs, the
three LDT and TSS entries in the GDT, both TSS interrupt stack pointers,
and the base and HIB aliases in the per-CPU descriptor index. The
bridge verifies that Linux's IDTR, GDTR and task register retain their
original values. The probe restores the snapshot before the final
adjusted BootKC digest check.

Haswell TCG and Ryzen nested KVM both reached the checkpoint, verified
the adjusted BootKC digest, ran the same-vCPU Linux syscall and powered
off. The positive serial log SHA-256 values are
`d0b365db51c983378055618dcc7111274e2792da87bd8d573645c5d8e94d93b8`
for Haswell TCG and
`4433be0bf3bac3233b30d3509269939e054d3870d2c9f81f640dfa358d635504`
for Ryzen nested KVM.

### Activate the bootstrap CPU descriptors

The `0025-lixnu-bootkc-activate-cpu.patch` profile verifies the BSP
descriptor image after the `vstart` checkpoint, then calls the original
`cpu_desc_load` at `0xffffff80024babe0` under the same XNU root. It
applies the slide to the verified CPU self pointer used by `%gs:0`.
The assembly bridge samples IDTR, GDTR, LDTR, TR and both GS bases
before restoring Linux. The test also verifies that the hardware set
the busy bit in the XNU TSS descriptor.

The restore uses a private copy of the Linux GDT with its TSS entry
marked available. Reloading TR reconstructs its cached state and sets
the busy bit in the copy. The bridge reinstalls the original GDTR and
IDTR, restores both GS bases and Linux CR3/CR2, and verifies that the
original Linux GDT bytes match. A whole-image digest check follows
restoration of the XNU write set.

Haswell TCG and Ryzen nested KVM both passed activation, the adjusted
BootKC digest check, a subsequent Linux syscall on the same vCPU,
and orderly VM power-off. Both profiles refused the three invalid
handoffs and completed Linux shutdown. Positive serial log SHA-256
values are
`54b5fa7cb1f35b2cf10d7ba7729322d5b500c00ca9677b1a5e570f548d29665e`
for Haswell TCG and
`53391ed6466d4a24b83fc0f1c8cb430f34b9770fb06ffeedc6faccebf8f44cb0`
for Ryzen nested KVM.

Activation runs in a disposable guest with maskable interrupts disabled.

### Configure the bootstrap syscall MSRs

The `0026-lixnu-bootkc-syscall-msrs.patch` profile calls the original
`cpu_syscall_init` at `0xffffff80024bac60` with the XNU root, descriptors
and GS bases active. The fixture slides the two verified HIB entry
pointers before sealing the image. The bridge samples STAR, LSTAR,
SFMASK and EFER, and verifies the Linux values after returning.

The first Ryzen KVM test shut down at the native `WRMSR` to
`IA32_SYSENTER_EIP` at `0xffffff80024bacae`. A debugger stopped before
the instruction with the high half of the XNU HIB address in EDX. The
KVM trace recorded shutdown during double-fault delivery. AMD specifies
SYSENTER for legacy mode. The fixture skips the three verified SYSENTER
writes on AMD and checks that their values match Linux's originals.
The Intel profile executes the original SYSENTER writes and verifies the
selector, target and stack. Teardown restores the original BootKC bytes
and verifies the adjusted image digest.
[AMD64 Architecture Programmer's Manual, Volume 2](https://www.amd.com/content/dam/amd/en/documents/processor-tech-docs/programmer-references/24593.pdf#page=95)

Both VM profiles passed the MSR checks, the adjusted BootKC digest,
the subsequent Linux syscall on the same vCPU, and VM power-off.
The positive serial log SHA-256 values are
`148622c6ca2d2d02335651f622a495568958873b48d793b664a4fe3902ab9a04`
for Haswell TCG and
`0d8c9c4ceb37bc8cbae8e2f02bf6f30f424dd74ae76377ee8d29d2bab90af463`
for Ryzen nested KVM.

### Enter i386_init on the XNU boot stack

The `0027-lixnu-bootkc-i386-init-entry.patch` profile continues through
the original BSP exit at `0xffffff80024c75e3`. It checks and slides the
BSP stack pointer in the CPU data. The native exit clears `early_boot`
and passes that pointer to `x86_init_wrapper`. The wrapper sets RSP to
the XNU stack at `0xffffff80021ab000` and calls `i386_init` at
`0xffffff8002bb15c0`.

The native prologue builds its frame and zeroes a local. The probe
verifies that write against a sentinel and checks the captured XNU frame
pointer and stack top. The test checkpoint at `0xffffff8002bb15dd`
unwinds the frame before `tsc_init`. A return trampoline restores the
Linux frame and stack before restoring the rest of the CPU state. The
probe restores the XNU stack page, globals and text edits before
verifying the adjusted BootKC digest.

Both VM profiles reached the checkpoint, ran the same-vCPU Linux syscall
after return and powered off. Both refused all three invalid inputs and
completed Linux shutdown. The positive serial log SHA-256 values are
`f0818ea8d450bdef8f05d71903bc16aad60326b087dc08e26733326452105002`
for Haswell TCG and
`dc0dc18001ba59ad488bc222d3fc0f26d5673705d3b54034f4b40425b179842d`
for Ryzen nested KVM.

### Initialize the TSC and XNU nanotime

The test now runs the original `tsc_init` at `0xffffff80024d8b20`
and `rtclock_early_init` at `0xffffff80024d3dc0` on the BSP stack.
Linux boots with `lapic=notscdeadline` so it calibrates the virtual
local APIC timer. The fixture supplies the live CPUID leaf 1 feature
bits and the Linux-calibrated TSC and APIC timer frequencies to the
digest-pinned XNU caches. XNU uses its VMM clock path. The fixture
skips the early diagnostic print while the console is unavailable.

The probe independently checks the native conversion factors, the
nanotime generation increment, and the clock copies. It brackets the
native timestamp with TSC reads on the same vCPU. The checkpoint at
`0xffffff8002bb15e7` restores the Linux context, and teardown restores
the XNU CPU cache and clock globals before verifying the BootKC digest.

| VM profile | TSC (kHz) | APIC timer (kHz) | Positive serial log SHA-256 |
| --- | ---: | ---: | --- |
| Haswell TCG | 3692941 | 999925 | `d481aa332b3ab13d32339824b66119f1852bba0a95e409f03497c89264d4d483` |
| Ryzen nested KVM | 3692934 | 999637 | `7a7b39e82c9f16c8f76690ae37b6bcec4da7452c40ff6757885df3ef0b516e20` |

Both valid guests verified the adjusted BootKC digest, ran the
same-vCPU Linux syscall and powered off.

### Trace early startup and order the STARTUP table

The next pass records `i386_init` and `kernel_startup_bootstrap`
through the original trace routine. The test verifies both event
payloads and their increasing XNU nanotime timestamps. It skips the
optional Intel performance trace and leaves machine-check setup under
Linux control during hosted execution.

At `0xffffff8002ba81f3`, the original startup routine sorts 3,274
records. The probe verifies subsystem and rank order and compares a
canonical digest of the full records before and after the native sort.
This detects missing, duplicated or altered entries even when the sort
reorders ties. The startup routine returns at the test checkpoint before
static-if and startup callbacks. The enclosing `i386_init` checkpoint
at `0xffffff8002bb16d2` returns to Linux.

Linux retains the sealed permissions on the fixed BootKC mapping.
Teardown restores the table and trace data from the verified staging
image after removing that mapping, then verifies the adjusted BootKC
digest.

Both VM profiles verified the startup stage, ran the same-vCPU Linux
syscall after return, and powered off. The positive serial log SHA-256
values are
`b0de3b53a3516f968f000fdd321b29ad59836363d16e2ade20cc3d451ffec270`
for Haswell TCG and
`532f37ce59ab8ac835fd61dad78240980659d010d29c4f34657fb5c7375f6c4b`
for Ryzen nested KVM.

### Dispatch a registered startup callback

The test now runs the registered static-if initializer after sorting
the full table. The pinned image has an empty static-if site list.
The fixture checks and slides its initializer and bounds before
sealing the image.

The original dispatcher at `0xffffff8002ba832e` receives a bounded
copy of the verified subsystem 1 record for `0xffffff8002ba817a`.
The copy lives at the bottom of the leased BSP stack. The probe
checks the native `tunables` trace event, both timeout stores, and the
startup cursor advancement. The dispatcher returns before publishing
phase completion. The full sorted table still passes the order and
permutation checks.

Both VM profiles verified the adjusted digest, returned to a Linux
syscall on the same vCPU, and powered off. Positive serial log SHA-256
values are
`5713d27d29c13debaad0b9ec5f4cb893c59a454494508631731b6048bf5c4c32`
for Haswell TCG and
`045d63acbba1084163f05cde36dfe9aabc5ee9fa40172892c27b5788e7334031`
for Ryzen nested KVM.

### Run the rank-zero boot-argument tunables

The dispatcher now consumes the timeout record and all 191 rank-zero
tunables that share the handler at `0xffffff8002ba86a7`. The lease-owned
stack holds the bounded record list and relocated copies of their
descriptors. The test checks descriptor and string bounds, destination
extents, and the exact `oslog_stream_size` descriptor. The complete
`STARTUP` table retains its original data and passes the native sort
and permutation checks.

Both dispatcher bounds use the same projected end. The fixture sets
`oslog_stream_size=16384` in the boot arguments and verifies the native
parser changed the pinned default of 8192 bytes. The test confirms the
dispatcher consumed 192 records, then returns before publishing phase
completion. Teardown restores the original value and checks the adjusted
BootKC digest.

The positive serial log SHA-256 values are
`6f921ee1a3796bd536a3c6cc382b23e7f697ebe3756db4f89a2f454935df9cf8`
for Haswell TCG and
`694516b37f4d7118bc80767a5bebef82d3b15caaf142abf696e22e9d9f4a46f5`
for Ryzen nested KVM.

Other tunable classes, the later startup phases, XNU exception delivery,
entry from a user-mode syscall, firmware runtime services and execution
via the outer BootKC entry remain pending.

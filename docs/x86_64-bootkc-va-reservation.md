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
  patches/linux/x86_64/0013-lixnu-bootkc-live-segment-permissions.patch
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
pages. Both released generation 1 after cleanup and powered off. Both
negative cases continued to Linux init without an image mapping. The
positive serial log digests are
`19d700937c330762ee8a751e0c1f05db485c9f400444eac0c92e8ee6313e9862` for TCG
and `5e54bf2dcae84886c0575eb0b2ae0477adb2a1c837f4918930e43f31c23cc0dc` for
nested KVM.

The test executes no BootKC instructions. A boot still requires
bootstrap data, the cooperative XNU entry path and validation of any
permission transitions the kernel needs after entry.

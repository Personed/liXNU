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

BootKC segment installation still requires binding the virtual span to the
owned physical lease, assigning segment permissions, and auditing aliases
and cleanup. The opt-in patch publishes no module interface.

# First Tahoe guest boot on a physical AMD PC

This procedure prepares a macOS Tahoe x86_64 recovery boot disk and a separate
install disk on Linux, then starts the installer with QEMU/KVM on a physical
AMD PC. The launcher uses KVM and passes the host CPU through to the guest;
OpenCore supplies the AMD kernel patches. This validates a macOS guest under
QEMU/KVM only. It does not run this project's `fki.ko` or `xnu.ko`, and it does
not count as native hosted-XNU or general AMD support.

The target guest is Tahoe 26.7.3, build `25G342`, matching the current x86_64
XNU artifact target and [Apple's Tahoe 26.7.3 release](https://support.apple.com/en-us/149719).
The Apple recovery command asks for `latest`, so Apple may change the returned
image. Record the installed version and build before counting the run against
that target.

## Host requirements

- A physical x86_64 Linux PC with an AMD CPU and AMD-V enabled in firmware.
- Readable and writable `/dev/kvm`; the launcher uses `ACCEL=kvm` and
  `CPU_MODEL=host` by default.
- The CPU feature floor checked by the launcher: SSE4.2, AVX, FMA, MOVBE,
  POPCNT, LZCNT (`lzcnt` or `abm`), BMI1, AVX2 and BMI2.
- Check the CPU family against the pinned AMD_Vanilla source below. That
  revision lists families 15h, 16h, 17h, and 19h; meeting the feature floor
  alone does not establish AMD patch support for another family.
- QEMU 10 or newer, `qemu-img`, OVMF 4 MiB firmware, `flock`, `sgdisk` from
  `gdisk`, and `mtools` (`mformat`, `mmd`, `mcopy`, and `mdir`).
- A graphical Linux session for the default GTK display. `QEMU_DISPLAY=sdl` can
  select SDL when that backend is installed.
- This launcher profile uses basic virtual VGA without 3D acceleration or a
  passed-through physical GPU. It can check installer/desktop reachability and
  basic input, but it does not test macOS graphics acceleration or host GPU
  compatibility.
- A locally supplied 64-character Apple SMC OSK value. Do not put it in the
  repository, the shell history, a log, or a PR comment.

For the package example below, use Debian 13 (Trixie) or Ubuntu 26.04
(Resolute): their official `qemu-system-x86` packages provide QEMU 10.0.13 and
10.2.1, respectively. Ubuntu 24.04 (Noble) currently provides QEMU 8.2.2,
below the launcher's minimum, so its `apt` package will be rejected by
preflight. Check your distribution's installed version before preparing the
images; use QEMU 10 or newer. See the official [Debian 13](https://packages.debian.org/trixie/qemu-system-x86),
[Ubuntu 26.04](https://packages.ubuntu.com/resolute/qemu-system-x86), and
[Ubuntu 24.04](https://packages.ubuntu.com/noble/qemu-system-x86) package listings.

On Debian 13 or Ubuntu 26.04, install:

```sh
sudo apt-get install qemu-system-x86 qemu-system-gui qemu-utils ovmf util-linux gdisk mtools curl unzip python3
```

Check the actual versions and hardware before preparing the image:

```sh
uname -m
uname -a
lscpu
qemu-system-x86_64 --version
test -c /dev/kvm && test -r /dev/kvm && test -w /dev/kvm
```

Resolve a failed KVM check before preparing images. If `/dev/kvm` is missing,
enable SVM/AMD-V in the PC's UEFI setup and try loading the AMD KVM module with
`sudo modprobe kvm_amd`. If Linux itself is a VM, its parent hypervisor must
expose nested virtualization; nested KVM still does not count as the required
physical-PC acceptance. If `/dev/kvm` exists but the current user cannot read
and write it, on Debian/Ubuntu add the user to the `kvm` group and then fully
log out and back in:

```sh
sudo usermod -aG kvm "$USER"
```

Record the CPU vendor/family/model, Linux kernel, QEMU version, available host
RAM, and whether the Linux host itself is running on bare metal. `/dev/kvm`
access alone does not distinguish a physical PC from a nested VM.

## Download Apple's recovery image

Use OpenCorePkg 1.0.8 and its published release asset. The SHA-256 below is the
GitHub release digest for `OpenCore-1.0.8-RELEASE.zip`:

```sh
VM_DIR="$HOME/VMs/xnulinux-tahoe26"
mkdir -p "$VM_DIR"
cd "$VM_DIR"
curl -fL -o OpenCore-1.0.8-RELEASE.zip \
  https://github.com/acidanthera/OpenCorePkg/releases/download/1.0.8/OpenCore-1.0.8-RELEASE.zip
printf '%s  %s\n' \
  2011e8b7216ecb2645d97ea710df965947edd406846e92050b9bc4190be6d27b \
  OpenCore-1.0.8-RELEASE.zip | sha256sum --check --strict
unzip -q OpenCore-1.0.8-RELEASE.zip -d OpenCore-1.0.8
```

The tag points to OpenCorePkg commit
[`6fe4d15cb66596d99d8cfedce69d8fc6dad71886`](https://github.com/acidanthera/OpenCorePkg/commit/6fe4d15cb66596d99d8cfedce69d8fc6dad71886).
Run the utility from the extracted release. It verifies Apple's image against
the accompanying signed chunklist as it downloads:

```sh
RECOVERY_DIR="$VM_DIR/com.apple.recovery.boot"
python3 "$VM_DIR/OpenCore-1.0.8/Utilities/macrecovery/macrecovery.py" \
  -o "$RECOVERY_DIR" \
  -b Mac-CFF7D910A743CAAF \
  -m 00000000000000000 \
  -os latest download
```

The board ID and `latest` command match OpenCorePkg's Tahoe recovery example.
`latest` is resolved by Apple's recovery service and is not a version pin.
Keep the returned `.dmg` and `.chunklist` together. Do not add either file to
Git.

## Prepare the AMD OpenCore configuration

The release archive contains the x86_64 EFI binaries and `Docs/Sample.plist`.
Use the sample as a schema, then create a configured EFI tree with the official
[OpenCore configuration reference](https://github.com/acidanthera/OpenCorePkg/blob/1.0.8/Docs/Configuration.pdf)
and the [Dortania macOS 26 notes](https://dortania.github.io/OpenCore-Install-Guide/extras/tahoe.html).
The sample plist is not a boot-ready configuration.

For the AMD guest, pin the AMD kernel patch source at commit
[`eaf52ef292abf4ebec899df6d48626569ba50cc6`](https://github.com/AMD-OSX/AMD_Vanilla/commit/eaf52ef292abf4ebec899df6d48626569ba50cc6): use its
[README](https://github.com/AMD-OSX/AMD_Vanilla/blob/eaf52ef292abf4ebec899df6d48626569ba50cc6/README.md)
and [`patches.plist`](https://github.com/AMD-OSX/AMD_Vanilla/blob/eaf52ef292abf4ebec899df6d48626569ba50cc6/patches.plist).
The README lists Tahoe 26 and states that `ProvideCurrentCpuInfo` is required.
Apply the AMD patch entries that cover Darwin kernel version 25 and set
`Kernel -> Quirks -> ProvideCurrentCpuInfo` to `true`. The default launcher
profile exposes four guest cores (`CPUS=4`); set the Darwin 25 core-count
replacement to `BA 04 00 00 00`. If you change the vCPU topology, use the guest's
physical core count, not the host's SMT thread count. Keep the other patch
fields and version limits from the pinned source; do not enable Intel-only
patches. Follow that pinned README for AMD generation-specific requirements,
including its Zen 4 IOPCIFamily note.

For this AMD desktop guest, use `MacPro7,1` in `PlatformInfo -> Generic ->
SystemProductName` and generate unique SMBIOS values for this VM. The board ID
passed to `macrecovery.py` selects Apple's recovery download; it does not have
to match the guest's SMBIOS model. The [Dortania AMD guide](https://dortania.github.io/OpenCore-Install-Guide/AMD/zen.html)
uses `MacPro7,1` for its AMD desktop example; its [SMBIOS guidance](https://dortania.github.io/OpenCore-Install-Guide/extras/smbios-support.html)
cautions AMD/iGPU-less systems against iMac models that expect an iGPU. The
[Tahoe notes](https://dortania.github.io/OpenCore-Install-Guide/extras/tahoe.html)
list the 2019 Mac Pro as supported. This virtual VGA profile still does not
test GPU acceleration. Do not copy another machine's serial values. Keep the
QEMU-provided Apple SMC device and do not add an SMC key to `config.plist`.
Create the EFI folder from the release files and install the configured plist:

```sh
EFI_DIR="$VM_DIR/EFI"
mkdir -p "$EFI_DIR"
cp -a "$VM_DIR/OpenCore-1.0.8/X64/EFI/BOOT" "$EFI_DIR/"
cp -a "$VM_DIR/OpenCore-1.0.8/X64/EFI/OC" "$EFI_DIR/"
cp "$VM_DIR/OpenCore-1.0.8/Docs/Sample.plist" "$EFI_DIR/OC/config.plist"
```

Edit `$EFI_DIR/OC/config.plist` before continuing. The commands above only
stage the release files and sample schema; they do not configure OpenCore for
the AMD virtual machine.

Validate the configured file with the Linux validator included in the same
OpenCore 1.0.8 release:

```sh
"$VM_DIR/OpenCore-1.0.8/Utilities/ocvalidate/ocvalidate.linux" \
  "$EFI_DIR/OC/config.plist"
```

The release-matched validator accepts the config path as its argument. A valid
result checks the OpenCore configuration structure; it does not prove that the
AMD patches are correct or that the VM will boot.

## Assemble the two virtual disks

The upstream `Utilities/macrecovery/build-image.sh` uses macOS `hdiutil` and
`diskutil`. This repository's helper builds the equivalent UEFI recovery source
on Linux with `sgdisk` and `mtools`; it does not download or modify Apple's
files.

```sh
scripts/x86_64/prepare-recovery-disk.sh \
  "$VM_DIR/tahoe-recovery.raw" \
  "$EFI_DIR" \
  "$RECOVERY_DIR"
qemu-img create -f qcow2 "$VM_DIR/tahoe-install.qcow2" 100G
```

The first disk is a sparse 4 GiB GPT/FAT32 UEFI boot source with OpenCore and
the Recovery image. The second disk is a new writable 100 GiB installation
target. The launcher creates a persistent overlay for the boot source, but
writes directly to `INSTALL_DISK`; always point it at a new, disposable qcow2
file. The install target's contents persist across VM runs. To start over,
create a new target image rather than reusing a disk with data you need.

## Preflight and launch

Set the two disk paths and read the OSK without echoing it:

```sh
export DISK="$VM_DIR/tahoe-recovery.raw"
export DISK_FORMAT=raw
export INSTALL_DISK="$VM_DIR/tahoe-install.qcow2"
export INSTALL_DISK_FORMAT=qcow2
read -r -s -p 'Apple SMC OSK (64 characters): ' APPLE_SMC_OSK
export APPLE_SMC_OSK
printf '\n'
scripts/x86_64/xnulinux-boot.sh --check
scripts/x86_64/xnulinux-boot.sh
unset APPLE_SMC_OSK
```

Use the same `STATE_DIR`, recovery image, and install target on each restart.
The default guest profile is 4 vCPUs and 8 GiB RAM. Set `CPUS` and `RAM_MB`
only after recording the chosen profile. The installer needs network access to
fetch the remaining macOS packages; the launcher provides user-mode networking
through QEMU's E1000 device.

## Boot sequence and run record

Start from the versioned [record template](x86_64-amd-qemu-kvm-first-boot-record-v1.template.json)
and check it against the [record schema](x86_64-amd-qemu-kvm-first-boot-record-v1.schema.json):

```sh
cp docs/x86_64-amd-qemu-kvm-first-boot-record-v1.template.json \
  "$VM_DIR/amd-tahoe-first-boot.json"
```

Fill every host, guest, artifact, and stage field as the run proceeds. Keep
`acceptance.status` as `pending` until the guest reaches the target build and
all listed shutdown and host-integrity stages pass. It may be marked `accepted`
only for confirmed AMD bare metal with AMD-V, accessible `/dev/kvm`, QEMU 10 or
newer, `ACCEL=kvm`, and Tahoe `26.7.3` / `25G342`. The schema rejects an
accepted record for TCG, a virtualized host, another CPU vendor, a different
guest build, or an incomplete boot/shutdown sequence. Schema validation checks
record consistency; it does not independently prove that the hardware or
evidence is genuine.

Record each stage independently:

1. `--check` prints `Preflight OK` for QEMU/KVM and both image files.
2. OVMF opens the OpenCore picker from the 4 GiB recovery disk.
3. OpenCore starts the Tahoe Recovery environment.
4. Disk Utility identifies the separate 100 GiB install target. Erase that
   target as GUID/APFS; do not erase the 4 GiB recovery disk.
5. `Reinstall macOS Tahoe` completes and the VM reboots. Keep the recovery disk
   attached, then choose the installed macOS entry in OpenCore.
6. The Tahoe desktop appears; verify keyboard, display, storage, networking,
   guest shutdown, QEMU exit, and that the Linux host remains responsive.
7. In the installed guest, record `sw_vers -productVersion` and
   `sw_vers -buildVersion`. The expected target is `26.7.3` / `25G342`.

Save a compact record with the date, CPU vendor/model/features, whether the
host is physical or virtual, host Linux/kernel and RAM, QEMU version, OpenCore
release, AMD_Vanilla commit, recovery image SHA-256, guest vCPU/RAM, disk sizes,
the furthest boot stage, guest version/build, display/input/network results,
shutdown result, and host integrity observations. Do not include the Apple SMC
OSK or SMBIOS serial values.

A successful QEMU/KVM guest boot on a physical AMD PC is evidence only for that
tested guest setup. It does not validate the native x86_64 Linux-hosted XNU
path, the ARM64 runtime, other AMD models, or universal PC compatibility.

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
  `gdisk`, and `mtools` (`mformat`, `mmd`, `mcopy`, `mdir`, and `mtype`).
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
sudo apt-get install qemu-system-x86 qemu-system-gui qemu-utils ovmf util-linux gdisk mtools curl unzip python3 python3-jsonschema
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
REPO_DIR="$(git rev-parse --show-toplevel)"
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

The release archive contains x86_64 EFI binaries and `Docs/Sample.plist`. That
sample is a schema, not a boot-ready configuration: it has example SMBIOS
values, `ProvideCurrentCpuInfo` disabled, the AMD MCE reporter disabler disabled,
`prev-lang:kbd` set to Russian, and points to `HfsPlus.efi`, while the pinned
release provides `OpenHfsPlus.efi`. The project generator applies the pinned AMD
patch set, enables the AMD MCE reporter disabler, clears the initial recovery
language preference so the first boot offers a language selector, creates the
QEMU profile, and fixes the HFS+ driver path. Before writing a config, it
verifies the source hashes for the OpenCore sample, AMD patches, and the exact
MCE disabler Info.plist in the EFI tree.

Use AMD_Vanilla commit
[`eaf52ef292abf4ebec899df6d48626569ba50cc6`](https://github.com/AMD-OSX/AMD_Vanilla/commit/eaf52ef292abf4ebec899df6d48626569ba50cc6):

```sh
curl -fL -o "$VM_DIR/AMD_Vanilla-patches.plist" \
  https://raw.githubusercontent.com/AMD-OSX/AMD_Vanilla/eaf52ef292abf4ebec899df6d48626569ba50cc6/patches.plist
```

Create a private SMBIOS input file for this VM. The template contains no real
machine identity; replace all four values with locally generated unique values
before running the generator. Use the [Dortania SMBIOS guidance](https://dortania.github.io/OpenCore-Install-Guide/extras/smbios-support.html)
for a MacPro7,1 identity. The generator requires a 12-character uppercase
alphanumeric SystemSerialNumber, a 17-character uppercase alphanumeric MLB, a
non-zero UUID, and a six-byte `ROM` encoded as 12 hexadecimal characters
without separators. Do not copy another machine's serial values.

```sh
cp "$REPO_DIR/docs/x86_64-amd-qemu-kvm-smbios.template.json" "$VM_DIR/smbios.json"
chmod 600 "$VM_DIR/smbios.json"
${EDITOR:-vi} "$VM_DIR/smbios.json"
```

For this AMD desktop guest, the generated config uses `MacPro7,1` in
`PlatformInfo -> Generic -> SystemProductName`. The board ID passed to
`macrecovery.py` selects Apple's recovery download; it does not have to match
the guest's SMBIOS model. The [Dortania AMD guide](https://dortania.github.io/OpenCore-Install-Guide/AMD/zen.html)
uses `MacPro7,1` for its AMD desktop example; its [SMBIOS guidance](https://dortania.github.io/OpenCore-Install-Guide/extras/smbios-support.html)
cautions AMD/iGPU-less systems against iMac models that expect an iGPU. The
[Tahoe notes](https://dortania.github.io/OpenCore-Install-Guide/extras/tahoe.html)
list the 2019 Mac Pro as supported. This virtual VGA profile still does not
test GPU acceleration. Keep the QEMU-provided Apple SMC device and do not add
an SMC key to `config.plist`.

Create the EFI folder from the release files and generate the configured
plist:

```sh
EFI_DIR="$VM_DIR/EFI"
mkdir -p "$EFI_DIR"
cp -a "$VM_DIR/OpenCore-1.0.8/X64/EFI/BOOT" "$EFI_DIR/"
cp -a "$VM_DIR/OpenCore-1.0.8/X64/EFI/OC" "$EFI_DIR/"
curl -fL -o "$VM_DIR/AppleMCEReporterDisabler-v1.0.0.zip" \
  https://raw.githubusercontent.com/dortania/OpenCore-Legacy-Patcher/b36abba19ce8494ae0e3e036df23b960ed61e56c/payloads/Kexts/Misc/AppleMCEReporterDisabler-v1.0.0.zip
printf '%s  %s\n' \
  79fb8659a4e8776fb3c8706d3e54e6f212579fb863d3823241ba0eca8ecb2a78 \
  "$VM_DIR/AppleMCEReporterDisabler-v1.0.0.zip" | sha256sum --check --strict
mkdir -p "$EFI_DIR/OC/Kexts"
unzip -oq "$VM_DIR/AppleMCEReporterDisabler-v1.0.0.zip" \
  'AppleMCEReporterDisabler.kext/*' -d "$EFI_DIR/OC/Kexts"
python3 "$REPO_DIR/scripts/x86_64/configure_opencore_amd.py" \
  --sample "$VM_DIR/OpenCore-1.0.8/Docs/Sample.plist" \
  --amd-patches "$VM_DIR/AMD_Vanilla-patches.plist" \
  --smbios-json "$VM_DIR/smbios.json" \
  --output "$EFI_DIR/OC/config.plist" \
  --vcpus 4
```

For a Zen 4/Ryzen 7000 host, add `--enable-zen4-iopci` as directed by the pinned
AMD_Vanilla README. The generator selects enabled Darwin 25.6.0 patches, sets
`ProvideCurrentCpuInfo`, updates the core-count replacement for `--vcpus`,
uses `MacPro7,1`, enables the picker, allows volume scanning, and sets Vault to
`Optional`. It writes SMBIOS values into the local EFI config but never prints
them. Do not add the local SMBIOS file or generated config to Git or to the run
record. The local input and generated config are mode `0600` on Linux, and the
generator rejects an SMBIOS input that is group/world-readable. The generated
core-count replacement must match launcher `CPUS`; if
you change vCPU topology from four cores, rerun the generator with the same
count as `--vcpus` and `CPUS` (use guest cores, not host SMT threads).
The kext archive is pinned to the
[`dortania/OpenCore-Legacy-Patcher` source commit](https://github.com/dortania/OpenCore-Legacy-Patcher/tree/b36abba19ce8494ae0e3e036df23b960ed61e56c/payloads/Kexts/Misc)
and checked by SHA-256. Its bundle reports version `1.2`; the upstream name is
`v1.0.0`. The [OpenCore Install Guide](https://dortania.github.io/OpenCore-Install-Guide/ktext.html#extras)
requires this kext on AMD with macOS 12.3+ for the affected `MacPro7,1` SMBIOS.
Do not omit it. Recovery-disk preflight fails unless the config enables it and
the matching bundle is present in the EFI tree.

Validate the configured file with the Linux validator included in the same
OpenCore 1.0.8 release:

```sh
"$VM_DIR/OpenCore-1.0.8/Utilities/ocvalidate/ocvalidate.linux" \
  "$EFI_DIR/OC/config.plist"
```

The release-matched validator accepts the config path as its argument. A valid
result checks the OpenCore configuration structure; it does not prove that the
AMD patches are correct or that the VM will boot. The recovery-disk packager
also fails before image creation when neither `OpenHfsPlus.efi` nor
`HfsPlus.efi` is present.

## Assemble the two virtual disks

The upstream `Utilities/macrecovery/build-image.sh` uses macOS `hdiutil` and
`diskutil`. This repository's helper builds the equivalent UEFI recovery source
on Linux with `sgdisk` and `mtools`; it does not download or modify Apple's
files.

```sh
"$REPO_DIR/scripts/x86_64/prepare-recovery-disk.sh" \
  "$VM_DIR/tahoe-recovery.raw" \
  "$EFI_DIR" \
  "$RECOVERY_DIR"
"$REPO_DIR/scripts/x86_64/create-install-disk.sh" \
  "$VM_DIR/tahoe-install.qcow2" 100
```

The first disk is a sparse 4 GiB GPT/FAT32 UEFI boot source with OpenCore and
the Recovery image. Before publishing the disk, the packager reads the
recovery files from the temporary FAT image and compares every DMG chunk to
its SHA-256 digest in the chunklist. The pinned `macrecovery.py` download step
verifies the Apple signature on the chunklist.

The second disk is a new writable 100 GiB installation target. The launcher
creates a persistent overlay for the boot source, but
writes directly to `INSTALL_DISK`; always point it at a new, disposable qcow2
file. Both output images are private to the current user (mode `0600`): the
recovery disk contains the generated SMBIOS config, and the install target may
hold guest data. The install target's contents persist across VM runs. To start
over, create a new target image rather than reusing a disk with data you need.
The install-disk helper refuses existing files and symlinks, stages the image
on the destination filesystem, and publishes it atomically without replacing a
destination created concurrently.

Record the downloaded image hashes and both disks' virtual sizes (not the
sparse files' allocated sizes) for the run record:

```sh
find "$RECOVERY_DIR" -maxdepth 1 -type f \
  \( -name '*.dmg' -o -name '*.chunklist' \) -print0 | sort -z | xargs -0 -r sha256sum
sha256sum "$VM_DIR/tahoe-recovery.raw"
for image in "$VM_DIR/tahoe-recovery.raw" "$VM_DIR/tahoe-install.qcow2"; do
  printf '%s: ' "$image"
  qemu-img info --output=json "$image" | python3 -c \
    'import json,sys; size=json.load(sys.stdin)["virtual-size"]; print(f"{size} bytes ({size // 1073741824} GiB)")'
done
```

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
"$REPO_DIR/scripts/x86_64/xnulinux-boot.sh" --check
"$REPO_DIR/scripts/x86_64/xnulinux-boot.sh"
unset APPLE_SMC_OSK
```

Use the same `STATE_DIR`, recovery image, and install target on each restart.
The default guest profile is 4 vCPUs and 8 GiB RAM. Set `CPUS` and `RAM_MB`
only after recording the chosen profile. The installer needs network access to
fetch the remaining macOS packages; the launcher provides user-mode networking
through QEMU's E1000 device.

## Boot sequence and run record

Start from the versioned [record template](x86_64-amd-qemu-kvm-first-boot-record-v1.template.json).
The guarded copy below preserves an existing record and gives a newly created
record mode `0600`:

```sh
RECORD_FILE="$VM_DIR/amd-tahoe-first-boot.json"
if [[ -e "$RECORD_FILE" || -L "$RECORD_FILE" ]]; then
  printf 'Keeping existing first-boot record: %s\n' "$RECORD_FILE"
else
  (umask 077; cp --no-clobber \
    "$REPO_DIR/docs/x86_64-amd-qemu-kvm-first-boot-record-v1.template.json" \
    "$RECORD_FILE")
fi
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

After filling or updating the JSON, validate that file directly. The validator
is read-only and enables the schema's `date-time` format checker, so a local
date such as `02/12/2026 20:22` is rejected:

```sh
python3 "$REPO_DIR/scripts/x86_64/validate_amd_qemu_acceptance_record.py" \
  "$VM_DIR/amd-tahoe-first-boot.json"
```

Record each stage independently:

1. `--check` prints `Preflight OK` for QEMU/KVM and both image files.
2. OVMF opens the OpenCore picker from the 4 GiB recovery disk.
3. OpenCore starts Tahoe Recovery and presents the language selector on the
   initial boot; choose the desired language.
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

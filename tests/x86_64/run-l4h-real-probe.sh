#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build and boot the x86_64 L4H foreign-domain probes against pinned upstream.
# This heavyweight harness is intentionally outside normal CI.  It uses Docker
# with Debian trixie because upstream pins its build/test environment there.
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
pin=69c0a8d24d2c0e6d830ff515b79f71c28baac9a9
src=${L4H_SRC:-${L4H_CACHE:-$HOME/.cache/xnulinux-l4h}/src}
home=${L4H_DOCKER_HOME:-${L4H_CACHE:-$HOME/.cache/xnulinux-l4h}/docker-home}
src=$(realpath -m "$src")
home=$(realpath -m "$home")
image=${L4H_DOCKER_IMAGE:-xnulinux-l4h:trixie}
timeout=${L4H_TIMEOUT:-300}

if [ ! -d "$src/.git" ]; then
  mkdir -p "$(dirname "$src")"
  git clone -q https://github.com/losfair/l4h "$src"
fi
if [ "$(git -C "$src" rev-parse HEAD)" != "$pin" ]; then
  git -C "$src" fetch -q origin "$pin"
fi
# The upstream overlay is deterministic: always reset the pinned tree before
# applying versioned downstream patches, and fail before patching if unrelated
# local content would make the base ambiguous.
git -C "$src" reset --hard -q "$pin"
if [ -n "$(git -C "$src" status --porcelain)" ]; then
  echo "L4H source tree is not clean at the pinned commit" >&2
  exit 1
fi
patch_dir="$repo/tests/x86_64/l4h-upstream-patches"
if [ -d "$patch_dir" ]; then
  mapfile -t l4h_patches < <(find "$patch_dir" -maxdepth 1 -type f -name '*.patch' | sort)
  for patch in "${l4h_patches[@]}"; do
    git -C "$src" apply --check "$patch" || {
      echo "L4H overlay patch does not apply: $patch" >&2
      exit 1
    }
  done
  for patch in "${l4h_patches[@]}"; do
    git -C "$src" apply "$patch"
  done
fi
git -C "$src" submodule update --init --recursive
mkdir -p "$home"

docker build -q -t "$image" - >/dev/null <<'DOCKERFILE'
FROM debian:trixie
RUN apt-get update -q && apt-get install -y -q --no-install-recommends \
    git ca-certificates curl xz-utils bzip2 wget sudo procps kmod \
    build-essential gcc g++ make python3 libelf-dev cpio rsync \
    busybox-static e2fsprogs erofs-utils gcc-aarch64-linux-gnu \
    libc6-dev-arm64-cross qemu-system-x86 qemu-utils gdb ovmf \
    grub-efi-amd64-bin grub-pc-bin mtools fdisk swtpm swtpm-tools \
    python3-cryptography acpica-tools cmake ninja-build python3-venv \
    libxml2-utils device-tree-compiler flex bison bc libssl-dev pahole \
    ccache clang libclang-dev && rm -rf /var/lib/apt/lists/*
DOCKERFILE

docker_args=(--rm -v "$src:/l4h" -v "$repo:/work:ro" -v "$home:/root" -w /l4h)
if [ -e /dev/kvm ]; then
  docker_args+=(--device=/dev/kvm)
fi

docker run "${docker_args[@]}" \
  "$image" bash -euxo pipefail -c '
    export PATH=/root/.cargo/bin:$PATH
    git config --global --add safe.directory "*"
    bash tools/ci-setup.sh x86_64
    mkdir -p build/tcg-qemu-bin
    cp /work/tests/x86_64/l4h-foreign-domain/qemu-tcg-wrapper.sh build/tcg-qemu-bin/qemu-system-x86_64
    chmod +x build/tcg-qemu-bin/qemu-system-x86_64
    # QEMU TCG exposes neither PCID nor x2APIC reliably in this profile. Use
    # the upstream shipped xapic-nopcid kernel variant rather than modifying upstream.
    L4H_KERNEL_VARIANT=xapic-nopcid L4H_LAPIC_MODE=XAPIC L4H_PCID=OFF \
        L4H_SKIM_WINDOW=OFF bash tools/build-kernel.sh
    bash tools/build-sdk.sh
    out=/l4h/build/fdruntime-probe
    rm -rf "$out"
    mkdir -p "$out/tree" "$out/mod"
    fsck.erofs --extract="$out/tree" build/linux-l4h/sdk.erofs >/dev/null
    cp /work/tests/x86_64/l4h-foreign-domain/Makefile \
       /work/tests/x86_64/l4h-foreign-domain/*.c \
       /work/tests/x86_64/l4h-foreign-domain/*.S "$out/mod/"
    make -s -C "$out/tree" M="$out/mod" modules >"$out/build.log" 2>&1 || {
      cat "$out/build.log"; exit 1;
    }
    tools/mkinitramfs.sh "$out/fdrt.cpio.gz" \
      /work/tests/x86_64/l4h-foreign-domain/init-fdrt \
      "$out/mod/l4h_fdprobe.ko" "$out/mod/l4h_fdruntime.ko" >/dev/null
    rm -f build/qemu.log
    PATH="/l4h/build/tcg-qemu-bin:$PATH" L4H_KERNEL_VARIANT=xapic-nopcid \
      L4H_QEMU_CPU="max,-vmx,-svm" L4H_DOM0_VCPUS=3 SEL4_PREFIX=/l4h/build/sel4-xapic-nopcid \
      L4H_GUEST_SDK=build/linux-l4h/sdk.erofs \
      L4H_TEST_FAIL_PATTERN="FDRT: (init runtime complete|FAIL runtime insmod)" \
        tools/run-dom0.sh "$out/fdrt.cpio.gz" "console=hvc0" '"$timeout"' >/dev/null || true
    grep -a "FDRT:\|l4h_fdprobe:" build/qemu.log || true
    if grep -aq "FDRT: FAIL" build/qemu.log; then exit 1; fi
    if grep -aqE "WARNING:|use-after-free|refcount_t:" build/qemu.log; then exit 1; fi
    grep -aq "FDRT: SDK" build/qemu.log
    grep -aq "l4h_fdprobe: PASS capability-probe" build/qemu.log
    grep -aq "FDRT: fpu PASS" build/qemu.log
    grep -aq "FDRT: fsgs PASS" build/qemu.log
    grep -aq "FDRT: foreign claim/collision/release/reclaim PASS" build/qemu.log
    grep -aq "FDRT: foreign wrong-owner/non-owner rejected" build/qemu.log
    grep -aq "FDRT: foreign invalid input rejected" build/qemu.log
    grep -aq "FDRT: foreign legacy unclaimed compatibility PASS" build/qemu.log
    grep -aq "FDRT: foreign multi-bit all-or-none PASS" build/qemu.log
    grep -aq "FDRT: foreign same-bit vCPU isolation PASS" build/qemu.log
    grep -aq "FDRT: foreign bit preserved across generic poll" build/qemu.log
    grep -aq "FDRT: cross-vcpu preempt PASS" build/qemu.log
    grep -aq "FDRT: timer PASS" build/qemu.log
    grep -aq "FDRT: lease write-flush PASS" build/qemu.log
    grep -aq "FDRT: lease token/state negatives PASS" build/qemu.log
    grep -aq "FDRT: lease memory ops PASS" build/qemu.log
    grep -aq "FDRT: lease inspect PASS" build/qemu.log
    grep -aq "FDRT: syscall/fault/resume PASS" build/qemu.log
    grep -aq "FDRT: user exception PASS" build/qemu.log
    grep -aq "FDRT: multi-domain lifecycle stress PASS" build/qemu.log
    grep -aq "FDRT: multi-domain vspace capacity PASS" build/qemu.log
    grep -aq "FDRT: multi-domain preempted cancel PASS" build/qemu.log
    grep -aq "FDRT: multi-domain rollback PASS" build/qemu.log
    grep -aq "FDRT: multi-domain concurrency PASS" build/qemu.log
    grep -aq "FDRT: aggregate activation rollback PASS" build/qemu.log
    grep -aq "FDRT: aggregate multi-context quorum PASS" build/qemu.log
    grep -aq "FDRT: inactive foreign retention/coalescing PASS" build/qemu.log
    grep -aq "FDRT: hostcall cancel callback-before-cleanup PASS" build/qemu.log
    grep -aq "FDRT: queued fault cancel/destroy PASS" build/qemu.log
    grep -aq "FDRT: concurrent stop/resume/destroy PASS" build/qemu.log
    grep -aq "FDRT: multi-domain PASS" build/qemu.log
    grep -aq "FDRT: PASS" build/qemu.log
  '
echo "L4H_REAL_RUNTIME_PROBE_PASS pin=$pin"

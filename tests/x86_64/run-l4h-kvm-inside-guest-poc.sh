#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Boot pinned L4H under nested KVM and run upstream's synthetic /dev/kvm test
# inside dom0.  This heavyweight harness is intentionally outside normal CI.
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
pin=69c0a8d24d2c0e6d830ff515b79f71c28baac9a9
variant=kvm-nohuge
src=${L4H_SRC:-${L4H_CACHE:-$HOME/.cache/xnulinux-l4h}/src}
home=${L4H_DOCKER_HOME:-${L4H_CACHE:-$HOME/.cache/xnulinux-l4h}/docker-home}
src=$(realpath -m "$src")
home=$(realpath -m "$home")
image=${L4H_DOCKER_IMAGE:-xnulinux-l4h:trixie}
timeout=${KVMTEST_TIMEOUT:-300}
case "$timeout" in
  [1-9]|[1-9][0-9]*) ;;
  *)
    echo "KVMPOC: FAIL KVMTEST_TIMEOUT must be a positive decimal integer without leading zeros" >&2
    exit 1
    ;;
esac

if [ ! -e /dev/kvm ]; then
  echo "KVMPOC: FAIL host has no /dev/kvm" >&2
  exit 1
fi
if ! grep -m1 '^flags' /proc/cpuinfo | grep -Eq '(^| )(vmx|svm)( |$)'; then
  echo "KVMPOC: FAIL host CPU exposes neither VMX nor SVM" >&2
  exit 1
fi

meltdown=$(cat /sys/devices/system/cpu/vulnerabilities/meltdown 2>/dev/null || true)
l1tf=$(cat /sys/devices/system/cpu/vulnerabilities/l1tf 2>/dev/null || true)
case "$meltdown" in
  *"Not affected"*) ;;
  *)
    echo "KVMPOC: FAIL host cannot establish Meltdown-safe non-SKIM VT-x operation: ${meltdown:-missing vulnerability report}" >&2
    exit 1
    ;;
esac
case "$l1tf" in
  *"SMT vulnerable"*)
    echo "KVMPOC: FAIL host cannot establish L1TF-safe VMX operation with SMT vulnerable: $l1tf" >&2
    exit 1
    ;;
  *"Not affected"*|*"VMX: conditional cache flushes"*|*"VMX: cache flushes"*) ;;
  *)
    echo "KVMPOC: FAIL host cannot establish L1TF-safe VMX operation: ${l1tf:-missing vulnerability report}" >&2
    exit 1
    ;;
esac

if [ ! -d "$src/.git" ]; then
  mkdir -p "$(dirname "$src")"
  git clone -q https://github.com/losfair/l4h "$src"
fi
if [ "$(git -C "$src" rev-parse HEAD)" != "$pin" ]; then
  git -C "$src" fetch -q origin "$pin"
  git -C "$src" checkout -q "$pin"
fi
git -C "$src" submodule update --init --recursive
if [ -n "$(git -C "$src" status --porcelain)" ]; then
  echo "KVMPOC: FAIL L4H source tree is not clean at the pinned commit" >&2
  exit 1
fi
mkdir -p "$home"

# Downstream harness configuration only: the upstream pin is untouched.  The
# current host does not expose pdpe1gb, while the upstream x86_64 kernel
# configuration enables seL4 1 GiB huge-page support and its boot code hangs
# without that CPU bit.  Shadow only the CMake seed file inside the disposable
# container view with the same file except KernelHugePage OFF.
config_src="$src/kernel/configs/l4h-x86_64.cmake"
config_override="$home/l4h-x86_64-kvm-nohuge.cmake"
config_tmp=$(mktemp "$home/l4h-x86_64-kvm-nohuge.cmake.XXXXXX")
trap 'rm -f "$config_tmp"' EXIT
sed 's/^set(KernelHugePage ON CACHE BOOL "")$/set(KernelHugePage OFF CACHE BOOL "")/' \
  "$config_src" >"$config_tmp"
if [ ! -f "$config_override" ] || ! cmp -s "$config_tmp" "$config_override"; then
  mv "$config_tmp" "$config_override"
else
  rm -f "$config_tmp"
fi
if [ "$(grep -c '^set(KernelHugePage OFF CACHE BOOL "")$' "$config_override")" -ne 1 ] ||
   grep -q '^set(KernelHugePage ON CACHE BOOL "")$' "$config_override"; then
  echo "KVMPOC: FAIL could not derive KernelHugePage OFF config from the pinned upstream file" >&2
  exit 1
fi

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

docker_args=(--rm -e "KVMTEST_TIMEOUT=$timeout" -v "$src:/l4h" -v "$repo:/work:ro" -v "$home:/root" -w /l4h \
  -v "$config_override:/l4h/kernel/configs/l4h-x86_64.cmake:ro" \
  -v "$repo/tests/x86_64/l4h-kvm-poc/init-kvmtest:/l4h/tests/guest/init-kvmtest:ro" \
  --device=/dev/kvm)

docker run "${docker_args[@]}" \
  "$image" bash -euxo pipefail -c '
    export PATH=/root/.cargo/bin:$PATH
    git config --global --add safe.directory "*"
    if [ ! -e /dev/kvm ]; then
      echo "KVMPOC: FAIL container has no /dev/kvm" >&2
      exit 1
    fi
    if ! grep -m1 "^flags" /proc/cpuinfo | grep -Eq "(^| )(vmx|svm)( |$)"; then
      echo "KVMPOC: FAIL container CPU exposes neither VMX nor SVM" >&2
      exit 1
    fi
    meltdown=$(cat /sys/devices/system/cpu/vulnerabilities/meltdown 2>/dev/null || true)
    l1tf=$(cat /sys/devices/system/cpu/vulnerabilities/l1tf 2>/dev/null || true)
    case "$meltdown" in
      *"Not affected"*) ;;
      *)
        echo "KVMPOC: FAIL container cannot establish Meltdown-safe non-SKIM VT-x operation: ${meltdown:-missing vulnerability report}" >&2
        exit 1
        ;;
    esac
    case "$l1tf" in
      *"SMT vulnerable"*)
        echo "KVMPOC: FAIL container cannot establish L1TF-safe VMX operation with SMT vulnerable: $l1tf" >&2
        exit 1
        ;;
      *"Not affected"*|*"VMX: conditional cache flushes"*|*"VMX: cache flushes"*) ;;
      *)
        echo "KVMPOC: FAIL container cannot establish L1TF-safe VMX operation: ${l1tf:-missing vulnerability report}" >&2
        exit 1
        ;;
    esac
    bash tools/ci-setup.sh x86_64
    L4H_KERNEL_VARIANT=kvm-nohuge L4H_LAPIC_MODE=XAPIC L4H_PCID=OFF \
        L4H_SKIM_WINDOW=OFF bash tools/build-kernel.sh
    gen=/l4h/build/sel4-kvm-nohuge/libsel4/include/kernel/gen_config.h
    { grep -q "^#define CONFIG_HUGE_PAGE  *0$" "$gen" ||
      grep -q "^/\* disabled: CONFIG_HUGE_PAGE \*/$" "$gen"; }
    grep -q "^#define CONFIG_VTX  *1$" "$gen"

    rm -f build/kvmpoc-run.log
    L4H_KERNEL_VARIANT=kvm-nohuge SEL4_PREFIX=/l4h/build/sel4-kvm-nohuge \
      L4H_QEMU_CPU="host,+invtsc" \
      tests/run-kvmtest.sh >build/kvmpoc-run.log 2>&1 || {
        cat build/kvmpoc-run.log
        grep -aE "KVMPOC|KVMTEST|kernel fault|qemu-system" build/qemu.log 2>/dev/null || true
        exit 1
      }
    cat build/kvmpoc-run.log
    grep -aE "KVMPOC|KVMTEST|kernel fault" build/qemu.log || true
    if grep -aqE "KVMPOC: FAIL|KVMTEST: FAIL|kernel fault|restarting dom0" build/qemu.log; then
      echo "KVMPOC: FAIL explicit failure marker in qemu.log" >&2
      exit 1
    fi
    grep -aq "KVMPOC: /dev/kvm present" build/qemu.log
    grep -aq "KVMTEST: API version" build/qemu.log
    grep -aq "KVMTEST: PASS" build/qemu.log
  '
echo "L4H_KVM_INSIDE_GUEST_POC_PASS pin=$pin variant=$variant"

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static validation for the validation-only L4H KVM-inside-guest PoC harness."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
RUN = ROOT / "tests/x86_64/run-l4h-kvm-inside-guest-poc.sh"
INIT = ROOT / "tests/x86_64/l4h-kvm-poc/init-kvmtest"
DOC = ROOT / "docs/x86_64-l4h-kvm-inside-guest-poc.md"
PIN = "69c0a8d24d2c0e6d830ff515b79f71c28baac9a9"


def fail(msg: str) -> None:
    print(f"test-l4h-kvm-inside-guest-poc: FAIL: {msg}", file=sys.stderr)
    sys.exit(1)


def require(text: str, needle: str, what: str) -> None:
    if needle not in text:
        fail(f"missing {what}: {needle}")


def main() -> None:
    if len(sys.argv) != 2:
        fail("usage: test-l4h-kvm-inside-guest-poc.py /path/to/l4h-upstream")
    upstream = Path(sys.argv[1])
    run = RUN.read_text()
    init = INIT.read_text()
    doc = DOC.read_text()

    require(run, PIN, "pinned L4H commit")
    require(run, "variant=kvm-nohuge", "dedicated downstream kernel variant")
    require(run, "host has no /dev/kvm", "explicit host /dev/kvm failure")
    require(run, "exposes neither VMX nor SVM", "explicit host virtualization failure")
    require(run, "container has no /dev/kvm", "explicit container /dev/kvm failure")
    require(run, "--device=/dev/kvm", "real KVM device passthrough")
    require(run, 'L4H_QEMU_CPU="host,+invtsc"', "nested hardware virtualization CPU profile")
    if "max,-vmx,-svm" in run:
        fail("harness must not hide VMX/SVM for the KVM evidence run")
    if "qemu-tcg-wrapper" in run:
        fail("harness must not use the TCG wrapper")

    require(run, "sed 's/^set(KernelHugePage ON CACHE BOOL", "downstream KernelHugePage override generation")
    require(run, "KernelHugePage OFF CACHE BOOL", "KernelHugePage OFF downstream configuration")
    require(run, "l4h-x86_64.cmake:ro", "read-only container config shadow")
    require(run, "disabled: CONFIG_HUGE_PAGE", "built-kernel hugepage validation")
    require(run, "CONFIG_VTX  *1", "built-kernel VT-x validation")
    require(run, "git -C \"$src\" status --porcelain", "clean pinned upstream tree check")
    if "git apply" in run or "sed -i" in run:
        fail("harness must not patch the pinned upstream source tree")

    require(run, "tests/run-kvmtest.sh", "upstream run-kvmtest.sh driver")
    require(run, "KVMTEST: FAIL|kernel fault|restarting dom0", "explicit runtime failure pattern")
    require(run, "KVMPOC: /dev/kvm present", "dom0 /dev/kvm evidence check")
    require(run, "KVMTEST: API version", "KVM API evidence check")
    require(run, "KVMTEST: PASS", "upstream KVM test pass check")
    require(init, "[ -c /dev/kvm ]", "initramfs /dev/kvm character-device check")
    require(init, "/bin/kvmtest", "initramfs upstream test execution")

    require(run, "Meltdown-safe non-SKIM VT-x", "Meltdown safety fail-closed check")
    require(run, "L1TF-safe VMX", "L1TF safety fail-closed check")
    require(run, "SMT vulnerable", "L1TF SMT-vulnerable rejection")
    require(run, "KVMTEST_TIMEOUT must be a positive decimal integer without leading zeros", "numeric timeout validation")
    require(run, "-e \"KVMTEST_TIMEOUT=$timeout\"", "Docker timeout environment passing")
    require(run, "cmp -s \"$config_tmp\" \"$config_override\"", "unchanged config cache preservation")
    require(run, "missing vulnerability report", "missing CPU vulnerability report failure")
    require(run, "/l4h/tests/guest/init-kvmtest:ro", "read-only initramfs shadow")
    if "KVMTEST_TIMEOUT='\"$timeout\"'" in run:
        fail("harness must not interpolate timeout into the container shell command")
    if "SKIM_WINDOW=ON" in run:
        fail("harness must not use SKIM because upstream disables VT-x/SVM with SKIM")
    if "rdcl_no" in run or "+pdpe1gb" in run:
        fail("harness must not fake CPU security or hugepage flags")

    upstream_test = upstream / "tests/run-kvmtest.sh"
    upstream_source = upstream / "tests/guest/kvmtest.c"
    upstream_init = upstream / "tests/guest/init-kvmtest"
    for path in (upstream_test, upstream_source, upstream_init):
        if not path.is_file():
            fail(f"missing pinned upstream file: {path}")
    upstream_run = upstream_test.read_text()
    upstream_kvmtest = upstream_source.read_text()
    require(upstream_run, "gcc -O2 -static -pthread", "upstream kvmtest build command")
    require(upstream_run, "tests/guest/kvmtest.c", "upstream kvmtest source use")
    require(upstream_run, "tools/run-dom0.sh", "upstream dom0 boot use")
    require(upstream_run, "KVMTEST: PASS", "upstream pass marker check")
    require(upstream_kvmtest, 'open("/dev/kvm", O_RDWR | O_CLOEXEC)', "upstream /dev/kvm open")
    require(upstream_kvmtest, "KVMTEST: PASS", "upstream kvmtest pass print")

    require(doc, PIN, "documented pinned commit")
    for phrase in (
        "not XNU",
        "not a macOS device model",
        "not FKI rollback",
        "not SMP XNU validation",
        "not production safety",
        "not physical-host validation",
        "not universal-PC evidence",
        "Meltdown",
        "L1TF",
        "SKIM",
        "not evidence that E is impossible in general",
        "CPU reports vulnerable to Rogue Data Cache Load",
        "boot_sys.c:926",
        "Mitigation: PTI",
        "VT-x stays off with the SKIM window",
        "before the conservative security preflight was added",
        "downstream harness configuration",
        "KernelHugePage OFF",
        "VT-x/AMD-V",
    ):
        require(doc, phrase, f"documented limitation: {phrase}")

    print("L4H_KVM_INSIDE_GUEST_POC_STATIC_PASS")


if __name__ == "__main__":
    main()

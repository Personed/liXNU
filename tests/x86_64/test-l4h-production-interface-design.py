#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate pinned evidence behind the integrated production-interface design."""
import pathlib
import subprocess
import sys

PIN = "69c0a8d24d2c0e6d830ff515b79f71c28baac9a9"
ROOT = pathlib.Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-l4h-production-interface-design.md"


def fail(msg: str) -> None:
    print(f"L4H_PRODUCTION_INTERFACE_DESIGN_FAIL {msg}")
    sys.exit(1)


def need(text: str, needle: str, label: str) -> None:
    if needle not in text:
        fail(label)


def main() -> None:
    if len(sys.argv) != 2:
        fail("usage: test-l4h-production-interface-design.py L4H_SRC")
    src = pathlib.Path(sys.argv[1])
    try:
        head = subprocess.check_output(["git", "-C", str(src), "rev-parse", "HEAD"], text=True, stderr=subprocess.DEVNULL).strip()
    except (subprocess.CalledProcessError, FileNotFoundError):
        fail("L4H_SRC is not a git checkout at the pinned upstream revision")
    if head != PIN:
        fail(f"unpinned L4H commit {head}; expected {PIN}")

    required = [
        "include/l4h/abi.h",
        "guest/linux/arch/l4h/kernel/vspace.c",
        "guest/linux/arch/l4h/kernel/ksyms.c",
        "guest/provider/user.c",
        "guest/provider/events.c",
        "host/l4h-vmmgr/src/guest.rs",
    ]
    missing = [name for name in required if not (src / name).is_file()]
    if missing:
        fail("L4H_SRC lacks required sparse paths: " + ", ".join(missing))

    doc = DOC.read_text()
    for phrase in [
        PIN,
        "validation-only design proposal",
        "does not implement upstream or runtime code",
        "Host/vmmgr-mediated create/lease/revoke",
        "Reserve foreign bits in the existing vCPU notification word",
        "Integrated provider scheduling operation",
        "Provider-mediated multiplexed timer service with kernel-owned state",
        "stop new activations",
        "cancel foreign timers",
        "unbind/release scheduling policy",
        "revoke/release the VSpace+ASID lease",
        "if no consumer is registered",
        "Linux reschedule/call-function/stop IPIs",
        "exact foreign-event bit allocation",
        "whether migration is supported",
        "A possible downstream-only follow-up lane",
        "does not freeze an ABI",
        "does not use XNU",
    ]:
        need(doc, phrase, f"design missing required scope/evidence phrase {phrase!r}")

    abi = (src / "include/l4h/abi.h").read_text()
    vspace = (src / "guest/linux/arch/l4h/kernel/vspace.c").read_text()
    ksyms = (src / "guest/linux/arch/l4h/kernel/ksyms.c").read_text()
    user = (src / "guest/provider/user.c").read_text()
    events = (src / "guest/provider/events.c").read_text()
    host_guest = (src / "host/l4h-vmmgr/src/guest.rs").read_text()

    need(abi, "L4H_SLOT_ASID_POOL      4   /* reserved */", "ASID pool is no longer reserved")
    need(abi, "pre-assigned (ASID-bearing) VSpace", "VSpace pool is no longer pre-assigned")
    need(abi, "L4H_VCPU_IPI            5", "IPI slot evidence changed")
    need(host_guest, "asids.assign(alloc, vs);", "host no longer assigns pool ASIDs")
    need(vspace, "l4h_vspace_get(void)", "borrowed VSpace acquisition evidence changed")
    need(vspace, "l4h_vspace_put(unsigned long root)", "borrowed VSpace return evidence changed")
    need(user, "seL4_TCB_SetSchedParams(u->tcb, v->ktcb, L4H_PRIO_USER, L4H_PRIO_USER", "fixed user scheduling evidence changed")
    need(user, "l4h_user_deschedule(u);", "preemption deschedule evidence changed")
    need(events, "v->timer_deadline = deadline;", "single timer deadline evidence changed")
    need(events, "__atomic_or_fetch(&t->ipi_pending, reasons, __ATOMIC_RELEASE);", "shared IPI reason evidence changed")
    need(events, "seL4_Poll(v->ntfn, &badge);", "generic notification collection evidence changed")
    for exported in ["l4h_tcb_sched", "l4h_tcb_bind_notification", "l4h_sc_unbind"]:
        if f"EXPORT_SYMBOL_GPL({exported})" in ksyms or f"EXPORT_SYMBOL({exported})" in ksyms:
            fail(f"design is stale: raw scheduling operation {exported} is now exported")

    print(f"L4H_PRODUCTION_INTERFACE_DESIGN_PASS pin={PIN}")
    print("scope=design-only,no-upstream,no-runtime,no-xnu,no-stable-abi,no-production-claim")


if __name__ == "__main__":
    main()

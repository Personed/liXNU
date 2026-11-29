#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate pinned upstream evidence behind the production-primitives assessment."""
import pathlib
import subprocess
import sys

PIN = "69c0a8d24d2c0e6d830ff515b79f71c28baac9a9"
ROOT = pathlib.Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-l4h-production-primitives-assessment.md"


def fail(msg: str) -> None:
    print(f"L4H_PRODUCTION_PRIMITIVES_FAIL {msg}")
    sys.exit(1)


def need(text: str, needle: str, label: str) -> None:
    if needle not in text:
        fail(label)


def main() -> None:
    if len(sys.argv) != 2:
        fail("usage: test-l4h-production-primitives.py L4H_SRC")
    src = pathlib.Path(sys.argv[1])
    try:
        head = subprocess.check_output(["git", "-C", str(src), "rev-parse", "HEAD"], text=True, stderr=subprocess.DEVNULL).strip()
    except (subprocess.CalledProcessError, FileNotFoundError):
        fail("L4H_SRC is not a git checkout at the pinned upstream revision")
    if head != PIN:
        fail(f"unpinned L4H commit {head}; expected {PIN}")
    required = [
        "include/l4h/guest.h",
        "include/l4h/abi.h",
        "guest/linux/arch/l4h/kernel/ksyms.c",
        "guest/linux/arch/l4h/kernel/vspace.c",
        "guest/linux/arch/l4h/kernel/time.c",
        "guest/linux/arch/l4h/kernel/smp.c",
        "guest/linux/arch/l4h/kernel/caps.c",
        "guest/provider/user.c",
        "guest/provider/sys.c",
        "guest/provider/events.c",
        "host/l4h-vmmgr/src/guest.rs",
        "host/l4h-vmmgr/src/main.rs",
    ]
    missing = [name for name in required if not (src / name).is_file()]
    if missing:
        fail("L4H_SRC lacks required sparse paths (add host/l4h-vmmgr/src): " + ", ".join(missing))
    doc = DOC.read_text()
    need(doc, PIN, "assessment does not pin upstream")
    need(doc, "does **not** implement or freeze a machine ABI", "assessment scope is not conservative")

    guest_h = (src / "include/l4h/guest.h").read_text()
    abi_h = (src / "include/l4h/abi.h").read_text()
    ksyms = (src / "guest/linux/arch/l4h/kernel/ksyms.c").read_text()
    vspace = (src / "guest/linux/arch/l4h/kernel/vspace.c").read_text()
    user = (src / "guest/provider/user.c").read_text()
    sys_c = (src / "guest/provider/sys.c").read_text()
    events = (src / "guest/provider/events.c").read_text()
    time_c = (src / "guest/linux/arch/l4h/kernel/time.c").read_text()
    smp_c = (src / "guest/linux/arch/l4h/kernel/smp.c").read_text()
    caps = (src / "guest/linux/arch/l4h/kernel/caps.c").read_text()
    host_guest = (src / "host/l4h-vmmgr/src/guest.rs").read_text()
    host_main = (src / "host/l4h-vmmgr/src/main.rs").read_text()

    enum_part = guest_h.split("enum l4h_obj_type", 1)[1].split("};", 1)[0]
    if "L4H_OBJ_PML4" in enum_part:
        fail("assessment is stale: upstream now has an ordinary PML4 object type")
    for needle in ["L4H_OBJ_PT", "L4H_OBJ_PD", "L4H_OBJ_PDPT", "L4H_NR_PT_LEVELS 3"]:
        need(guest_h, needle, f"guest ABI lacks expected paging evidence {needle}")
    obj_table = sys_c.split("static const seL4_Word obj_type", 1)[1].split("};", 1)[0]
    if "PML4Object" in obj_table:
        fail("assessment is stale: provider object translation now includes a root PML4 type")
    need(obj_table, "[L4H_OBJ_PDPT] = seL4_X86_PDPTObject", "provider x86 PDPT translation evidence changed")
    pt_map = sys_c.split("int l4h_pt_map", 1)[1].split("int l4h_tcb_configure_user", 1)[0]
    if "PML4" in pt_map:
        fail("assessment is stale: l4h_pt_map now handles a root PML4 type")
    need(abi_h, "L4H_SLOT_ASID_POOL      4   /* reserved */", "ASID-pool slot evidence changed")
    need(abi_h, "pre-assigned (ASID-bearing) VSpace", "VSpace pool evidence changed")
    need(host_guest, "object_cap::<cap_type::VSpace>(alloc, PML4_BP)", "host does not create pool PML4s as assessed")
    need(host_guest, "asids.assign(alloc, vs);", "host ASID assignment evidence changed")
    need(host_guest, "pub const DEFAULT_VSPACES: usize = 64;", "default VSpace pool size changed")
    need(host_main, ".max(h.cfg.dom0_vcpus as usize)", "dom0 VSpace floor evidence changed")
    need(vspace, "nr_vs - nr_lent - 1 < (int)nr_cpu_ids", "borrowed-pool capacity evidence changed")
    need(vspace, "EXPORT_SYMBOL_GPL(l4h_vspace_get);", "l4h_vspace_get export evidence changed")
    need(vspace, "EXPORT_SYMBOL_GPL(l4h_vspace_put);", "l4h_vspace_put export evidence changed")

    for sym in ["l4h_tcb_sched", "l4h_tcb_bind_notification", "l4h_sc_unbind"]:
        need(guest_h, sym, f"provider ABI no longer declares {sym}")
        if f"EXPORT_SYMBOL_GPL({sym});" in ksyms:
            fail(f"assessment is stale: {sym} is now exported")
    need(user, "seL4_TCB_SetSchedParams(u->tcb, v->ktcb, L4H_PRIO_USER, L4H_PRIO_USER,", "fixed user-priority bind evidence changed")
    need(user, "v->sc_u, u->fault_ep", "fixed SC_U bind evidence changed")
    need(user, "l4h_user_deschedule(u);", "preempt descheduling evidence changed")
    need(guest_h, "int fault_ep_vcpu;", "uctx fault-endpoint ownership evidence changed")
    need(guest_h, "int sc_vcpu;", "uctx scheduling ownership evidence changed")

    need(events, "__atomic_or_fetch(&t->ipi_pending, reasons, __ATOMIC_RELEASE);", "IPI reason ordering evidence changed")
    need(events, "seL4_Signal(L4H_CPTR(L4H_SLOT_VCPU(cpu) + L4H_VCPU_IPI));", "IPI signal slot evidence changed")
    if "EXPORT_SYMBOL_GPL(l4h_send_ipi);" in ksyms:
        fail("assessment is stale: l4h_send_ipi is now exported")
    need(smp_c, "l4h_send_ipi(cpu, IPI_RESCHEDULE);", "Linux shared IPI evidence changed")
    need(abi_h, "#define L4H_BADGE_TIMER", "timer badge evidence changed")
    need(abi_h, "#define L4H_BADGE_IPI", "IPI badge evidence changed")

    need(events, "v->timer_deadline = deadline;", "shared timer deadline evidence changed")
    need(events, "seL4_TCB_SetTimer(v->ktcb, deadline, L4H_BADGE_TIMER);", "single timer programming evidence changed")
    need(time_c, "l4h_timer_arm(l4h_rdtsc() + (delta << L4H_TIMER_SHIFT));", "Linux clockevent sharing evidence changed")
    need(time_c, "l4h_timer_arm(0);", "Linux clockevent shutdown evidence changed")
    need(events, "void l4h_wait_briefly(void)", "provider shared-wait evidence changed")

    need(caps, "EXPORT_SYMBOL_GPL(l4h_obj_alloc);", "object allocation export evidence changed")
    need(caps, "EXPORT_SYMBOL_GPL(l4h_obj_free);", "object free export evidence changed")
    need(ksyms, "EXPORT_SYMBOL_GPL(l4h_user_run);", "user-run export evidence changed")
    need(ksyms, "EXPORT_SYMBOL_GPL(l4h_signal);", "signal export evidence changed")

    runtime = (ROOT / "tests/x86_64/l4h-foreign-domain/fdrt_main.c").read_text()
    init_tail = runtime.split("err = fdrt_run_loop", 1)[1]
    ordered = [
        ("fdrt_lease_destroy(s, &s->lease.h, s->lease.h.revoke_token)", "lease destroy before rollback"),
        ("fdrt_frame_put(&shared)", "frame rollback after lease destroy"),
        ("fdrt_frame_put(&zero)", "zero-frame rollback after lease destroy"),
        ("fdrt_frame_put(&prog)", "program-frame rollback after lease destroy"),
        ("fdrt_cleanup(s)", "object cleanup after frame rollback"),
    ]
    pos = -1
    for needle, label in ordered:
        new_pos = init_tail.find(needle, pos + 1)
        if new_pos < 0:
            fail(f"runtime probe rollback order missing {label}")
        pos = new_pos

    destroy = runtime.split("static int fdrt_lease_destroy", 1)[1].split("\n}\n", 1)[0]
    destroy_ordered = [
        ("l4h_tcb_suspend(u->tcb)", "suspend before frame rollback"),
        ("l4h_user_deschedule(u)", "deschedule before frame rollback"),
        ("l4h_page_unmap(f->obj.cptr)", "frame unmap after deschedule"),
        ("l4h_vspace_flush(s->lease.root)", "root flush after frame unmap"),
        ("fdrt_lease_cleanup_objects(s)", "object cleanup after root flush"),
        ("l4h_vspace_put(s->lease.root)", "borrowed-root return after object cleanup"),
    ]
    pos = -1
    for needle, label in destroy_ordered:
        new_pos = destroy.find(needle, pos + 1)
        if new_pos < 0:
            fail(f"runtime probe destroy order missing {label}")
        pos = new_pos
    cleanup = runtime.split("static void fdrt_cleanup", 1)[1].split("static int fdrt_signal_thread", 1)[0]
    cleanup_ordered = [
        "fdrt_lease_destroy(s, &s->lease.h, s->lease.h.revoke_token)",
        "fdrt_lease_cleanup_objects(s)",
        "l4h_vspace_put(s->vspace)",
    ]
    pos = -1
    for needle in cleanup_ordered:
        pos = cleanup.find(needle, pos + 1)
        if pos < 0:
            fail("runtime probe cleanup lacks ordered lease/object/borrowed-VSpace teardown")

    for phrase in [
        "independent dynamic VSpace ownership",
        "production scheduling/priority",
        "general production IPI interface",
        "single deadline",
        "shared per vCPU memory",
        "Recommended sequencing",
    ]:
        need(doc, phrase, f"assessment missing conclusion {phrase}")

    print(f"L4H_PRODUCTION_PRIMITIVES_PASS pin={PIN}")
    print("result=bounded-existing-exports,production-gaps-require-upstream-design,no-xnu,no-stable-abi")


if __name__ == "__main__":
    main()

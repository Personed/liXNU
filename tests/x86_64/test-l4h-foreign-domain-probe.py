#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the pinned upstream evidence behind the L4H foreign-domain probe."""
import pathlib
import re
import subprocess
import sys
import tempfile

PIN = "69c0a8d24d2c0e6d830ff515b79f71c28baac9a9"
ROOT = pathlib.Path(__file__).resolve().parents[2]
PROBE = ROOT / "tests/x86_64/l4h-foreign-domain/l4h_fdprobe.c"


def fail(msg: str) -> None:
    print(f"L4H_FOREIGN_DOMAIN_PROBE_FAIL {msg}")
    sys.exit(1)


def need(text: str, needle: str, label: str) -> None:
    if needle not in text:
        fail(label)


def compile_check() -> None:
    """Syntax-compile the module against strict stubs copied from the pinned API shape.

    This is not an L4H SDK build; it only catches local C syntax/signature drift
    in environments where no L4H kernel tree exists.
    """
    with tempfile.TemporaryDirectory() as td:
        inc = pathlib.Path(td) / "include"
        (inc / "linux").mkdir(parents=True)
        (inc / "linux/module.h").write_text(
            "#pragma once\n#include <stdbool.h>\n"
            "#define __init\n#define __exit\n"
            "#define module_init(x)\n#define module_exit(x)\n"
            "#define MODULE_DESCRIPTION(x)\n#define MODULE_LICENSE(x)\n"
        )
        (inc / "linux/printk.h").write_text(
            "#pragma once\n#define ENOMEM 12\n#define EINVAL 22\n"
            "static inline int pr_err(const char *fmt, ...) { (void)fmt; return 0; }\n"
            "static inline int pr_info(const char *fmt, ...) { (void)fmt; return 0; }\n"
        )
        (inc / "linux/smp.h").write_text(
            "#pragma once\nstatic inline int smp_processor_id(void) { return 0; }\n"
        )
        api = (
            "#pragma once\n#include <stdbool.h>\n"
            "enum { L4H_OBJ_TCB = 1, L4H_OBJ_ENDPOINT = 2, L4H_OBJ_REPLY = 6 };\n"
            "enum { L4H_RIGHTS_ALL = 15 };\n"
            "struct l4h_obj { unsigned long cptr; void *chunk; unsigned long pad; };\n"
            "unsigned long l4h_provider_features(void);\nint l4h_this_vcpu_id(void);\n"
            "unsigned long l4h_uctx_alloc_badge(void);\nunsigned long l4h_empty_cnode_cptr(void);\n"
            "unsigned long l4h_slot_alloc(void);\nvoid l4h_slot_free(unsigned long);\nvoid l4h_slot_delete(unsigned long);\n"
            "int l4h_obj_alloc(int, int, struct l4h_obj *);\nvoid l4h_obj_free(struct l4h_obj *);\n"
            "int l4h_cnode_mint(unsigned long, int, unsigned long, int, int, unsigned long);\n"
            "unsigned long l4h_vspace_get(void);\nvoid l4h_vspace_put(unsigned long);\n"
            "int l4h_tcb_configure_user(unsigned long, unsigned long, unsigned long);\n"
            "int l4h_tcb_set_space(unsigned long, unsigned long, unsigned long, unsigned long);\n"
            "int l4h_tcb_set_flags(unsigned long, unsigned long, unsigned long);\n"
            "int l4h_tcb_suspend(unsigned long);\nunsigned long l4h_fpu_state_size(void);\n"
        )
        (inc / "l4h_sys.h").write_text(api)
        (inc / "l4h_caps.h").write_text("#pragma once\n")
        (inc / "l4h_vspace.h").write_text("#pragma once\n")
        cmd = [
            "gcc", "-fsyntax-only", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
            "-I", str(inc), str(PROBE),
        ]
        r = subprocess.run(cmd, text=True, capture_output=True)
        if r.returncode:
            print(r.stderr)
            fail("stub syntax compile failed")
    print("compile=stub-syntax-only")


def main() -> None:
    if len(sys.argv) != 2:
        fail("usage: test-l4h-foreign-domain-probe.py /path/to/l4h-upstream")
    src = pathlib.Path(sys.argv[1]).resolve()
    if not (src / "DESIGN.md").is_file():
        fail(f"not an L4H upstream checkout: {src}")
    head = subprocess.check_output(["git", "-C", str(src), "rev-parse", "HEAD"], text=True).strip()
    if head != PIN:
        fail(f"unpinned L4H commit {head}; expected {PIN}")

    probe = PROBE.read_text()
    ksyms = (src / "guest/linux/arch/l4h/kernel/ksyms.c").read_text()
    caps = (src / "guest/linux/arch/l4h/kernel/caps.c").read_text()
    vspace = (src / "guest/linux/arch/l4h/kernel/vspace.c").read_text()
    abitest = (src / "tests/guest/abitest/sel4.c").read_text()
    guest_h = (src / "include/l4h/guest.h").read_text()

    enum_m = re.search(r"enum l4h_obj_type\s*\{(?P<body>.*?)\};", guest_h, re.S)
    if not enum_m:
        fail("l4h_obj_type enum missing from pinned guest.h")
    obj_values = {}
    value = -1
    for raw in enum_m.group("body").split(","):
        item = raw.split("/*", 1)[0].strip()
        if not item.startswith("L4H_OBJ_"):
            continue
        name = item.split()[0]
        value += 1
        obj_values[name] = value
    expected_obj_values = {"L4H_OBJ_TCB": 1, "L4H_OBJ_ENDPOINT": 2, "L4H_OBJ_REPLY": 6}
    for name, expected in expected_obj_values.items():
        if obj_values.get(name) != expected:
            fail(f"pinned {name} is {obj_values.get(name)}, expected {expected}")
    need(guest_h, "#define L4H_RIGHTS_ALL		15", "pinned L4H_RIGHTS_ALL is not 15")

    for sym in ["l4h_obj_alloc", "l4h_obj_free", "l4h_slot_alloc", "l4h_slot_delete"]:
        need(caps, f"EXPORT_SYMBOL_GPL({sym});", f"missing caps export {sym}")
    for sym in [
        "l4h_provider_features", "l4h_this_vcpu_id", "l4h_cnode_mint",
        "l4h_tcb_configure_user", "l4h_tcb_set_space", "l4h_tcb_set_flags",
        "l4h_tcb_suspend", "l4h_tcb_resume", "l4h_user_run", "l4h_user_run_ex",
        "l4h_user_sync_regs", "l4h_fpu_read", "l4h_fpu_write", "l4h_fpu_state_size",
        "l4h_timer_arm", "l4h_signal", "l4h_user_deschedule",
    ]:
        need(ksyms, f"EXPORT_SYMBOL_GPL({sym});", f"missing module export {sym}")
    for sym in ["l4h_tcb_sched", "l4h_tcb_bind_notification", "l4h_sc_unbind", "l4h_send_ipi"]:
        if re.search(rf"EXPORT_SYMBOL(?:_GPL)?\({sym}\)", ksyms):
            fail(f"unexpected module export for gap primitive {sym}")
    need(vspace, "out of the pool", "vspace_get pool evidence missing")
    need(vspace, "fewer VSpaces than", "vspace_get finite-pool constraint missing")

    # The upstream test-only harness proves the shape of a repairable fault:
    # receive VMFault, map a frame at the faulting address, reply, then continue.
    need(abitest, "seL4_Fault_VMFault", "abitest VMFault evidence missing")
    need(abitest, "Map a zero page there and restart the instruction", "abitest repairable-fault evidence missing")
    need(abitest, "seL4_TCB_SetTimer", "abitest timer evidence missing")
    need(abitest, "seL4_TCB_ReadFPU", "abitest FPU evidence missing")

    for sym in [
        "l4h_vspace_get", "l4h_obj_alloc", "l4h_slot_alloc", "l4h_uctx_alloc_badge",
        "l4h_empty_cnode_cptr", "l4h_cnode_mint", "l4h_tcb_configure_user",
        "l4h_tcb_set_space", "l4h_tcb_set_flags", "l4h_vspace_put",
    ]:
        need(probe, sym, f"probe does not exercise {sym}")
    if re.search(r"\bseL4_", probe):
        fail("probe uses direct libsel4 calls")
    for sym in ["l4h_tcb_sched", "l4h_tcb_bind_notification", "l4h_sc_unbind", "l4h_send_ipi"]:
        if sym in probe:
            fail(f"probe assumes non-exported scheduling/IPI primitive {sym}")
    for phrase in ["FAIL closed", "generation", "not a complete foreign-kernel domain"]:
        need(probe, phrase, f"probe missing fail-closed/scope marker {phrase}")

    compile_check()
    validator_source = pathlib.Path(__file__).read_text()
    need(validator_source, "enum { L4H_OBJ_TCB = 1, L4H_OBJ_ENDPOINT = 2, L4H_OBJ_REPLY = 6 };\\n", "stub object constants differ from pin")
    need(probe, "L4H_OBJ_ENDPOINT", "probe endpoint constant reference missing")
    print("constants=pin-match L4H_OBJ_TCB=1 L4H_OBJ_ENDPOINT=2 L4H_OBJ_REPLY=6 L4H_RIGHTS_ALL=15")
    print(f"L4H_FOREIGN_DOMAIN_PROBE_PASS pin={PIN}")
    print("gaps=independent-vspace-ownership,scheduling-priority,cross-vcpu-interruption-ipi,runtime-syscall-fault-probe")


if __name__ == "__main__":
    main()

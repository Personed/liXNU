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
RUNTIME = ROOT / "tests/x86_64/l4h-foreign-domain/fdrt_main.c"
USER_ASM = ROOT / "tests/x86_64/l4h-foreign-domain/fdrt_user.S"
HARDENING_DOC = ROOT / "docs/x86_64-l4h-execution-ownership-hardening.md"


def fail(msg: str) -> None:
    print(f"L4H_FOREIGN_DOMAIN_PROBE_FAIL {msg}")
    sys.exit(1)


def need(text: str, needle: str, label: str) -> None:
    if needle not in text:
        fail(label)


def compile_check() -> None:
    """Syntax-compile the modules against strict stubs copied from the pinned API shape.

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
            "#pragma once\n#define ENOMEM 12\n#define EINVAL 22\n#define EIO 5\n#define ENODEV 19\n#define ETIMEDOUT 110\n#define EBUSY 16\n"
            "static inline int pr_err(const char *fmt, ...) { (void)fmt; return 0; }\n"
            "static inline int pr_info(const char *fmt, ...) { (void)fmt; return 0; }\n"
        )
        (inc / "linux/kernel.h").write_text(
            "#pragma once\n#include <limits.h>\n#define PAGE_SIZE 4096\n#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))\n#include \"printk.h\"\n"
        )
        (inc / "linux/smp.h").write_text(
            "#pragma once\nstatic inline int smp_processor_id(void) { return 0; }\nint smp_call_function_single(int, void (*)(void *), void *, int);\n"
        )
        (inc / "linux/atomic.h").write_text(
            "#pragma once\ntypedef struct { int counter; } atomic_t;\n#define ATOMIC_INIT(i) { (i) }\n"
            "static inline int atomic_read(const atomic_t *v) { return v->counter; }\n"
            "static inline void atomic_set(atomic_t *v, int i) { v->counter = i; }\nstatic inline int atomic_xchg(atomic_t *v, int i) { int old = v->counter; v->counter = i; return old; }\nstatic inline void atomic_inc(atomic_t *v) { v->counter++; }\nstatic inline int atomic_inc_return(atomic_t *v) { return ++v->counter; }\n"
        )
        (inc / "linux/completion.h").write_text(
            "#pragma once\nstruct completion { unsigned long done; };\n"
            "static inline void init_completion(struct completion *c) { c->done = 0; }\n"
            "static inline void reinit_completion(struct completion *c) { c->done = 0; }\n"
            "static inline void complete(struct completion *c) { c->done = 1; }\n"
            "static inline unsigned long wait_for_completion_timeout(struct completion *c, unsigned long timeout) { (void)c; return timeout; }\n"
            "static inline void wait_for_completion(struct completion *c) { (void)c; }\n"
        )
        (inc / "linux/cpu.h").write_text(
            "#pragma once\n#define nr_cpu_ids 4\n#define for_each_online_cpu(c) for ((c) = 0; (c) < 4; (c)++)\n"
        )
        (inc / "linux/mutex.h").write_text("#pragma once\nstruct mutex { unsigned long locked; };\n#define DEFINE_MUTEX(name) struct mutex name = { 0 }\nstatic inline void mutex_init(struct mutex *m) { m->locked = 0; }\nstatic inline void mutex_lock(struct mutex *m) { m->locked = 1; }\nstatic inline void mutex_unlock(struct mutex *m) { m->locked = 0; }\n")
        (inc / "linux/jiffies.h").write_text(
            "#pragma once\nextern unsigned long jiffies;\n#define time_before(a,b) ((long)((b) - (a)) > 0)\n#define msecs_to_jiffies(ms) (ms)\n"
        )
        (inc / "linux/errno.h").write_text("#pragma once\n#include \"printk.h\"\n")
        (inc / "linux/delay.h").write_text(
            "#pragma once\nstatic inline void msleep(unsigned int ms) { (void)ms; }\nstatic inline void udelay(unsigned int us) { (void)us; }\n"
        )
        (inc / "linux/kthread.h").write_text(
            "#pragma once\nstruct task_struct { unsigned long dummy; };\n"
            "#define IS_ERR(p) ((unsigned long)(p) > (unsigned long)-4096)\n"
            "#define PTR_ERR(p) ((long)(p))\n"
            "struct task_struct *kthread_create(int (*)(void *), void *, const char *, ...);\n"
            "void kthread_bind(struct task_struct *, unsigned int);\n"
            "int kthread_stop(struct task_struct *);\nint kthread_should_stop(void);\n"
            "int wake_up_process(struct task_struct *);\n"
        )
        (inc / "linux/gfp.h").write_text(
            "#pragma once\n#define GFP_KERNEL 0\n#define __GFP_ZERO 0\nstruct page;\n"
            "struct page *alloc_page(unsigned int);\nvoid __free_page(struct page *);\n"
        )
        (inc / "linux/mm.h").write_text(
            "#pragma once\nstruct page { unsigned long dummy; };\n"
            "static inline void *page_address(struct page *p) { return (void *)p; }\n"
        )
        (inc / "linux/preempt.h").write_text(
            "#pragma once\nstatic inline void preempt_disable(void) {}\nstatic inline void preempt_enable(void) {}\n"
        )
        (inc / "linux/spinlock.h").write_text(
            "#pragma once\ntypedef struct { unsigned long lock; } spinlock_t;\n"
            "static inline void spin_lock_init(spinlock_t *l) { l->lock = 0; }\n"
            "static inline void spin_lock_irqsave(spinlock_t *l, unsigned long f) { (void)f; l->lock = 1; }\n"
            "static inline void spin_unlock_irqrestore(spinlock_t *l, unsigned long f) { (void)f; l->lock = 0; }\n"
        )
        (inc / "linux/sched.h").write_text("#pragma once\n#define TASK_INTERRUPTIBLE 1\n#define TASK_RUNNING 0\nstatic inline void cond_resched(void) {}\nstatic inline void set_current_state(int s) { (void)s; }\nstatic inline void __set_current_state(int s) { (void)s; }\nvoid schedule(void);\n")
        (inc / "linux/slab.h").write_text(
            "#pragma once\n#include <stddef.h>\nvoid *kzalloc(size_t, unsigned int);\nvoid *kcalloc(size_t, size_t, unsigned int);\nvoid kfree(const void *);\n"
        )
        (inc / "linux/string.h").write_text(
            "#pragma once\n#include <string.h>\n"
        )
        (inc / "asm").mkdir()
        (inc / "asm/processor.h").write_text("#pragma once\nvoid l4h_poll_events(void);\n")
        api = (
            "#pragma once\n#include <stdbool.h>\n#include <limits.h>\n"
            "enum { L4H_OBJ_UNTYPED = 0, L4H_OBJ_TCB = 1, L4H_OBJ_ENDPOINT = 2, L4H_OBJ_NOTIFICATION = 3, L4H_OBJ_CNODE = 4, L4H_OBJ_SCHED_CONTEXT = 5, L4H_OBJ_REPLY = 6, L4H_OBJ_FRAME = 7, L4H_OBJ_PT = 8, L4H_OBJ_PD = 9, L4H_OBJ_PDPT = 10 };\n"
            "enum { L4H_RIGHTS_ALL = 15, L4H_RIGHT_WRITE = 1 };\n"
            "enum { L4H_ERR_FAILED_LOOKUP = 6, L4H_ERR_DELETE_FIRST = 8 };\n"
            "enum { L4H_PROT_READ = 1, L4H_PROT_WRITE = 2, L4H_PROT_EXEC = 4, L4H_PROT_DEFER_FLUSH = 8 };\n"
            "enum { L4H_NR_PT_LEVELS = 3 };\n"
            "enum { L4H_STOP_NONE = 0, L4H_STOP_SYSCALL, L4H_STOP_PAGEFAULT, L4H_STOP_EXCEPTION, L4H_STOP_INTERRUPT };\n"
            "enum { L4H_UCTX_NONE = 0, L4H_UCTX_FRESH, L4H_UCTX_FAULTED, L4H_UCTX_PREEMPTED };\n"
            "enum { L4H_GP_R15 = 0, L4H_GP_R14 = 1, L4H_GP_R13 = 2, L4H_GP_R12 = 3, L4H_GP_BP = 4, L4H_GP_BX = 5, L4H_GP_R11 = 6, L4H_GP_R10 = 7, L4H_GP_R9 = 8, L4H_GP_R8 = 9, L4H_GP_AX = 10, L4H_GP_CX = 11, L4H_GP_DX = 12, L4H_GP_SI = 13, L4H_GP_DI = 14, L4H_GP_ORIG_AX = 15, L4H_GP_IP = 16, L4H_GP_EFLAGS = 18, L4H_GP_SP = 19 };\n"
            "#define L4H_ROOT_DEPTH 20\n#define L4H_SLOT_VCPU(v) (64 + (v) * 8)\n#define L4H_VCPU_EP 1\n#define L4H_VCPU_NTFN 2\n#define L4H_VCPU_IPI 5\n#define L4H_BADGE_TIMER (1ull << 0)\n#define L4H_BADGE_IPI (1ull << 1)\n#define L4H_EVENT_FOREIGN_PENDING 0\n#define L4H_EVENT_FOREIGN_OWNERS 1\n#define L4H_CPTR(root) (root)\n#define READ_ONCE(x) (x)\n#define WRITE_ONCE(x,v) ((x) = (v))\n"
            "extern const int l4h_pt_level_obj[L4H_NR_PT_LEVELS];\n"
            "struct l4h_obj { unsigned long cptr; void *chunk; unsigned long pad; };\n"
            "struct l4h_bootinfo { unsigned long ram_base_va; unsigned long long nr_vspaces; };\n"
            "extern const struct l4h_bootinfo *l4h_bootinfo;\n"
            "struct l4h_uctx { unsigned long tcb, reply, fault_ep; int fault_ep_vcpu; int sc_vcpu; int state; int stop; unsigned long vspace; unsigned long badge; unsigned long fault_addr; unsigned long fault_ip; unsigned long fault_code; unsigned long exc_number; int regs_valid; int regs_dirty; int fp_state; };\n"
            "struct l4h_event_page { unsigned long pending[1]; unsigned long long steal_ns; unsigned long long idle_ticks; unsigned long long host_cap; unsigned long long idle_since; unsigned long long io_flags; unsigned long long idle_seq; unsigned long reserved[2]; };\nstruct l4h_vcpu { int id; int online; unsigned long ktcb, ep, ntfn, sc_u; struct l4h_event_page *evt; void *ipcbuf; unsigned long long timer_deadline; unsigned long ipi_pending; unsigned long ntfn_pending; int irqs_enabled; int irqs_pending; int in_irq; int in_console; struct l4h_uctx *sc_owner; };\n"
            "#define L4H_MAX_VCPUS 64\nextern struct l4h_vcpu l4h_vcpus[L4H_MAX_VCPUS];\n"
            "unsigned long l4h_provider_features(void);\nint l4h_this_vcpu_id(void);\n"
            "unsigned long l4h_uctx_alloc_badge(void);\nunsigned long l4h_empty_cnode_cptr(void);\n"
            "unsigned long l4h_slot_alloc(void);\nvoid l4h_slot_free(unsigned long);\nvoid l4h_slot_delete(unsigned long);\n"
            "int l4h_obj_alloc(int, int, struct l4h_obj *);\nvoid l4h_obj_free(struct l4h_obj *);\n"
            "int l4h_cnode_copy(unsigned long, int, unsigned long, int, int);\n"
            "int l4h_cnode_mint(unsigned long, int, unsigned long, int, int, unsigned long);\n"
            "unsigned long l4h_vspace_get(void);\nvoid l4h_vspace_put(unsigned long);\n"
            "int l4h_page_map(unsigned long, unsigned long, unsigned long, int);\nint l4h_page_unmap(unsigned long);\nint l4h_vspace_flush(unsigned long);\n"
            "void *l4h_kernel_va_get(unsigned long);\nvoid l4h_kernel_va_put(void *);\nunsigned long l4h_kernel_map_frame(unsigned long, unsigned long);\n"
            "int l4h_pt_map(int, unsigned long, unsigned long, unsigned long);\n"
            "int l4h_tcb_configure_user(unsigned long, unsigned long, unsigned long);\n"
            "int l4h_tcb_set_space(unsigned long, unsigned long, unsigned long, unsigned long);\n"
            "int l4h_tcb_set_flags(unsigned long, unsigned long, unsigned long);\n"
            "int l4h_tcb_suspend(unsigned long);\nunsigned long l4h_fpu_state_size(void);\nint l4h_fpu_read(struct l4h_uctx *, void *, unsigned long);\nint l4h_fpu_write(struct l4h_uctx *, const void *, unsigned long);\nvoid l4h_timer_arm(unsigned long long);\n"
            "int l4h_user_run(struct l4h_uctx *, unsigned long *, int);\nvoid l4h_user_sync_regs(struct l4h_uctx *, unsigned long *);\nvoid l4h_user_sync_seg(struct l4h_uctx *, unsigned long *);\n"
            "void l4h_user_mark_dirty(struct l4h_uctx *, int);\n"
            "void l4h_user_deschedule(struct l4h_uctx *);\nvoid l4h_poll_events(void);\nvoid l4h_signal(unsigned long);\nunsigned long l4h_foreign_events_collect(unsigned long);\nint l4h_foreign_events_claim(unsigned long, unsigned long);\nint l4h_foreign_events_release(unsigned long, unsigned long);\nint l4h_foreign_events_collect_owned(unsigned long, unsigned long, unsigned long *);\n"
        )
        (inc / "l4h_sys.h").write_text(api)
        (inc / "l4h").mkdir()
        (inc / "l4h/provider-registers.h").write_text("#pragma once\n")
        (inc / "l4h_caps.h").write_text("#pragma once\n")
        (inc / "l4h_vspace.h").write_text("#pragma once\n")
        for source in [PROBE, RUNTIME]:
            cmd = [
                "gcc", "-fsyntax-only", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
                "-I", str(inc), str(source),
            ]
            r = subprocess.run(cmd, text=True, capture_output=True)
            if r.returncode:
                print(r.stderr)
                fail(f"stub syntax compile failed for {source.name}")
    print("compile=stub-syntax-only runtime=stub-syntax-only")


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
    runtime = RUNTIME.read_text()
    user_asm = USER_ASM.read_text()
    if not HARDENING_DOC.is_file():
        fail("execution-ownership hardening documentation is missing")
    hardening_doc = HARDENING_DOC.read_text()
    for phrase in [
        "validation-only", "not production inactive-domain wakeup", "must fail closed",
        "not a production multi-context scheduler", "not a complete proof of every late fault race",
        "not a production hostcall ABI", "Timer multiplexing remains unresolved",
        "does not establish production scheduling", "XNU execution", "physical-host support",
    ]:
        need(hardening_doc, phrase, f"hardening doc missing boundary {phrase}")
    ksyms = (src / "guest/linux/arch/l4h/kernel/ksyms.c").read_text()
    caps = (src / "guest/linux/arch/l4h/kernel/caps.c").read_text()
    vspace = (src / "guest/linux/arch/l4h/kernel/vspace.c").read_text()
    abitest = (src / "tests/guest/abitest/sel4.c").read_text()
    guest_h = (src / "include/l4h/guest.h").read_text()
    abi_h = (src / "include/l4h/abi.h").read_text()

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
    need(guest_h, "#define L4H_RIGHT_WRITE		1", "pinned L4H_RIGHT_WRITE is not 1")
    for phrase in [
        "#define L4H_SLOT_VCPU_BASE      64", "#define L4H_VCPU_STRIDE         8",
        "#define L4H_VCPU_EP             1", "#define L4H_VCPU_IPI            5",
        "#define L4H_BADGE_TIMER", "#define L4H_BADGE_IPI",
    ]:
        need(abi_h, phrase, f"pinned ABI constant missing/changed: {phrase}")

    for sym in ["l4h_obj_alloc", "l4h_obj_free", "l4h_slot_alloc", "l4h_slot_delete"]:
        need(caps, f"EXPORT_SYMBOL_GPL({sym});", f"missing caps export {sym}")
    for sym in [
        "l4h_provider_features", "l4h_this_vcpu_id", "l4h_cnode_mint",
        "l4h_tcb_configure_user", "l4h_tcb_set_space", "l4h_tcb_set_flags",
        "l4h_tcb_suspend", "l4h_tcb_resume", "l4h_user_run", "l4h_user_run_ex",
        "l4h_user_sync_regs", "l4h_fpu_read", "l4h_fpu_write", "l4h_fpu_state_size",
        "l4h_timer_arm", "l4h_signal", "l4h_user_deschedule", "l4h_cnode_copy",
        "l4h_page_map", "l4h_pt_map",
    ]:
        need(ksyms, f"EXPORT_SYMBOL_GPL({sym});", f"missing module export {sym}")
    need(ksyms, "EXPORT_SYMBOL(l4h_poll_events);", "missing module export l4h_poll_events")
    for sym in ["l4h_kernel_va_get", "l4h_kernel_va_put", "l4h_kernel_map_frame"]:
        need(vspace, f"EXPORT_SYMBOL_GPL({sym});", f"missing module export {sym}")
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
    provider_user = (src / "guest/provider/user.c").read_text()
    need(provider_user, "seL4_ReplyRecv", "provider ReplyRecv evidence missing")
    need(provider_user, "gp[HOST_IP] = seL4_GetMR(seL4_UnknownSyscall_FaultIP) + 2", "provider x86 syscall IP normalization missing")
    need(provider_user, "seL4_TCB_SetSchedParams", "provider scheduling binding evidence missing")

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

    for sym in [
        "l4h_user_run", "l4h_tcb_configure_user", "l4h_kernel_va_get",
        "l4h_kernel_map_frame", "l4h_page_unmap", "l4h_page_map", "l4h_pt_map",
        "l4h_user_deschedule",
    ]:
        need(runtime, sym, f"runtime probe does not exercise {sym}")
    for phrase in [
        "L4H_STOP_SYSCALL", "L4H_STOP_PAGEFAULT", "L4H_STOP_EXCEPTION", "FDRT_GETPID_RESULT", "post-fault exit",
        "l4h_signal", "L4H_VCPU_IPI", "L4H_BADGE_IPI", "cross-vcpu preempt PASS",
        "l4h_fpu_read", "l4h_fpu_write", "l4h_fpu_state_size", "FDRT_FPU_XSAVE_SIZE 832",
        "FDRT_XSAVE_XMM0", "FDRT_XSAVE_XMM1", "FDRT_XSAVE_XSTATE_BV", "fpu PASS",
        "l4h_user_sync_seg", "FDRT_GP_FS_BASE 21", "FDRT_GP_GS_BASE 22", "FDRT_USER_FS", "FDRT_USER_GS", "fsgs PASS",
        "l4h_timer_arm", "timer_saved_deadline", "fdrt_restore_timer", "timer PASS",
        "l4h_user_sync_regs", "exc_number != 6", "user exception PASS",
        "fdrt_lease_create", "fdrt_lease_negative_tests", "lease token/state negatives PASS",
        "lease inspect PASS", "fdrt_lease_protect_frame", "fdrt_lease_unmap_frame", "FDRT_LEASE_QUOTA_SINGLE",
    ]:
        need(runtime, phrase, f"runtime probe missing {phrase}")
    need(runtime, "shared_words[1]", "runtime probe lacks user-running rendezvous")
    need(runtime, "shared_words[8]", "runtime probe lacks in-spin heartbeat rendezvous")
    need(runtime, "fdrt_timer_event", "runtime probe lacks coalesced timer consumption")
    need(runtime, "timer_was_armed", "runtime probe does not capture timer arming before IPI handling")
    need(runtime, "fdrt_user_spin - fdrt_user_prog", "runtime probe lacks preempted spin-IP evidence")
    need(runtime, "l4h_user_run(s->lease.uctx, gp, 1)", "runtime probe does not read registers on interrupt")
    need(runtime, "fdrt_clear_badges", "runtime probe does not clear timer and IPI badges separately")
    need(runtime, "iter < 1024", "runtime probe lacks sufficient causal retry budget")
    need(runtime, "WRITE_ONCE(s->shared_words[0], 1UL)", "runtime probe lacks timer release marker")
    need(runtime, "fdrt_rdtsc() < s->timer_deadline", "runtime probe lacks timer deadline causality")
    need(runtime, "l4h_timer_arm(s->timer_saved_deadline)", "runtime probe does not restore the Linux vCPU deadline")
    init_body = runtime.split("static int __init fdrt_init", 1)[1]
    if init_body.index("err = fdrt_lease_negative_tests(s)") > init_body.index("preempt_disable()"):
        fail("lease negative tests allocate temporary state while preemption is disabled")
    if init_body.index("FDRT: lease inspect PASS") > init_body.index("fdrt_lease_destroy(s, &s->lease.h"):
        fail("positive lease inspect does not precede synchronous lease teardown")
    if init_body.index("fdrt_lease_destroy(s, &s->lease.h") > init_body.index("preempt_enable()"):
        fail("positive lease destroy does not mediate TCB/scheduling teardown on the pinned vCPU")
    for phrase in [
        "fdrt_lease_run(s, gp)", "fdrt_lease_note_stop(s, gp)", "l4h_user_sync_regs(&s->u, gp)",
        "(s->u.fault_code & 0x13) != 0x3", "FDRT_LEASE_MAX_FRAMES", "fdrt_lease_frame_add",
        "fdrt_lease_frame_remove", "fdrt_lease_cleanup_objects", "l4h_vspace_put(s->lease.root)",
        "tmp->u.sc_vcpu = -1", "if (quota_class != FDRT_LEASE_QUOTA_SINGLE)", "fdrt_disarm_signaler(s)", "FDRT: lease write-flush PASS", "shared_flush_seen",
        "fdrt_lease_map_frame(struct fdrt_state *s, const struct fdrt_lease_handle *h",
        "fdrt_lease_protect_frame(struct fdrt_state *s, const struct fdrt_lease_handle *h",
        "fdrt_lease_unmap_frame(struct fdrt_state *s, const struct fdrt_lease_handle *h",
        "struct l4h_uctx *uctx", "s->lease.uctx = u", "!u->tcb || !u->reply || !u->fault_ep",
    ]:
        need(runtime, phrase, f"lease lifecycle integration missing {phrase}")
    timer_body = runtime.split("static int fdrt_timer_event", 1)[1].split("static int fdrt_run_loop", 1)[0]
    if "s->timer_seen = true;\n\tif (s->shared_flush_seen)\n\t\tWRITE_ONCE(s->shared_words[0], 1UL);" not in timer_body:
        fail("timer release marker is not conditional on write-flush evidence")
    flush_release = "s->shared_flush_seen = true;\n\t\t\tif (s->timer_seen)\n\t\t\t\tWRITE_ONCE(s->shared_words[0], 1UL);"
    if flush_release not in runtime:
        fail("write-flush completion does not release a timer-ready spin")
    cleanup_body = runtime.split("static int fdrt_md_cleanup(struct fdrt_md_domain *d)", 1)[1].split("static int fdrt_md_cleanup_pair", 1)[0]
    timeout_result = "if (!wait_for_completion_timeout(&d->cleanup_done, FDRT_MD_TIMEOUT))\n\t\terr = -ETIMEDOUT;\n\telse\n\t\terr = d->cleanup_result;"
    if timeout_result not in cleanup_body:
        fail("cleanup timeout is not preserved over late cleanup success")
    sd_signal = runtime.split("static int fdrt_signal_thread", 1)[1].split("static const int fdrt_pt_level_obj", 1)[0]
    if "l4h_signal(s->foreign_signal)" not in sd_signal or "L4H_VCPU_IPI" in sd_signal:
        fail("single-domain probe does not use the attributed foreign notification cap")
    for phrase in [
        "FDRT_SD_FOREIGN_BADGE (1ull << 34)", "sd foreign probe observed",
        "foreign bit preserved across generic poll", "foreign_poll_tested",
        "foreign poll not generic-capable", "irqs_enabled", "in_irq", "foreign_pending",
        "fdrt_foreign_events_collect(s, FDRT_SD_FOREIGN_BADGE)", "foreign bit not moved",
        "FDRT_SD_FOREIGN_OWNER 3ul", "foreign claim/collision/release/reclaim PASS",
        "foreign wrong-owner/non-owner rejected", "fdrt_foreign_claim", "fdrt_foreign_release",
        "fdrt_foreign_pending_read", "fdrt_foreign_negative_tests", "FDRT_NEG_BIT0 (1ull << 35)",
        "FDRT_NEG_BIT1 (1ull << 36)", "foreign invalid input rejected",
        "foreign legacy unclaimed compatibility PASS", "foreign multi-bit all-or-none PASS",
        "FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(0, FDRT_NEG_OWNER)",
        "FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(1ull << 31, FDRT_NEG_OWNER)",
        "FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(FDRT_NEG_BIT0, 0x100)",
        "FDRT_NEG_INVALID_COLLECT(FDRT_NEG_BIT0, 0x100", "FDRT_NEG_LEGACY_INVALID(1ull << 40",
        "FDRT_NEG_LEGACY_INVALID(FDRT_NEG_BIT0 | (1ull << 31)",
        "FDRT_NEG_INVALID_COLLECT(FDRT_NEG_BIT0 | (1ull << 40)",
        "owners_before = fdrt_foreign_owner_word_read", "bits_before = fdrt_foreign_bits_present",
        "mixed-high release", "foreign mixed-owner release owner accepted", "foreign mixed-owner release mutated owners", "foreign partial collision mutated bit0 owner", "foreign partial collision mutated bit1 owner",
        "foreign partial-owner collect accepted", "foreign partial-owner collect consumed", "foreign negative-test residue",
        "sd linux IPI deferred", "controlled_window", "atomic_set(&s->signal_arm, 0)",
        "l4h_poll_events();\n\t\t\tatomic_set(&s->signal_arm, 1)",
    ]:
        need(runtime, phrase, f"single-domain attributed probe missing {phrase}")
    for phrase in [
        "fdrt_md_rollback_validation", "fdrt_md_concurrency_validation", "FDRT_MD_INJECT_AFTER_VSPACE",
        "FDRT_MD_INJECT_AFTER_MAPPINGS", "FDRT_MD_INJECT_AFTER_OBJECTS", "FDRT_MD_INJECT_AFTER_CONFIGURE",
        "multi-domain rollback PASS", "md rollback injection", "multi-domain concurrency PASS", "multi-domain PASS",
        "fdrt_md_cleanup_thread", "l4h_tcb_suspend(u->tcb)", "l4h_user_deschedule(u)",
        "fdrt_frame_put(&d->shared)", "fdrt_frame_put(&d->prog)", "fdrt_cleanup(s)",
        "kthread_bind(d->runner, d->cpu)", "kthread_bind(d->signaler, origin_cpu)",
        "fdrt_md_concurrency_evidence", "overlapping < 4", "a->preempts != 1 || b->preempts != 1",
        "fdrt_md_orchestrator", "control vCPU plus two foreign vCPUs", "kthread_bind(t, control_cpu)",
        "atomic_set(&d->signal_arm, 1)", "atomic_set(&d->signal_arm, 0)", "l4h_poll_events",
        "fdrt_md_lifecycle_stress", "FDRT_MD_LIFECYCLE_CYCLES 8", "multi-domain lifecycle stress PASS",
        "fdrt_md_vspace_capacity_validation", "l4h_bootinfo->nr_vspaces", "md vspace exhaustion PASS",
        "multi-domain vspace capacity PASS", "FDRT_MD_INJECT_ROUNDS 2",
        "fdrt_md_cancel_validation", "FDRT_MD_CANCEL_CYCLES 4", "fdrt_md_preempted_inactive",
        "multi-domain preempted cancel PASS", "reverse = cycle & 1", "l4h_vcpus[d->cpu].sc_owner",
        "FDRT_MD_FOREIGN_BADGE_SHIFT 32", "FDRT_MD_FOREIGN_OWNER(id)", "L4H_VCPU_NTFN", "s->foreign_signal",
        "l4h_signal(s->foreign_signal)", "md linux IPI deferred", "fdrt_md_noise_fn", "smp_call_function_single",
        "fdrt_md_noise_drain", "fdrt_md_noise_barrier_fn", "noise_done", "L4H_RIGHT_WRITE",
        "fdrt_foreign_isolation_test", "FDRT_ISO_FOREIGN_BADGE (1ull << 37)",
        "foreign same-bit vCPU isolation PASS", "fdrt_iso_released", "foreign_isolation_test",
        "fdrt_md_quorum_validation", "fdrt_md_enterable", "aggregate activation rollback PASS", "aggregate multi-context quorum PASS",
        "FDRT_MD_INJECT_AFTER_CONFIGURE", "fdrt_md_inactive_validation", "inactive foreign retention/coalescing PASS",
        "l4h_signal(s->foreign_signal);\n\tl4h_signal(s->foreign_signal)",
        "l4h_foreign_events_collect_owned(badge, FDRT_FOREIGN_WRONG_OWNER",
        "job->first != badge", "job->second", "wakeup=validation-only-fail-closed",
        "fdrt_md_hostcall_cancel_validation", "hostcall cancel callback-before-cleanup PASS",
        "callback_complete_seq", "cancel_request_seq", "cleanup_after_callback_seq", "shared_words[11]",
        "wait_for_completion_timeout(&d->callback_done", "fdrt_md_faulted_cancel_validation",
        "FDRT_MD_RUN_FAULT", "WRITE_ONCE(a->s->shared_words[0], 2UL)",
        "queued fault cancel/destroy PASS", "a->s->u.state != L4H_UCTX_FAULTED",
        "fdrt_md_concurrent_ops_validation", "FDRT_MD_OP_DESTROY", "mutex_lock(&fdrt_md_ops_lock)",
        "concurrent stop/resume/destroy PASS", "fdrt_md_op_acceptable", "atomic_inc(job->arrived)",
    ]:
        need(runtime, phrase, f"multi-domain probe missing {phrase}")
    md_cleanup = runtime.split("static int fdrt_md_cleanup_thread", 1)[1].split("static int fdrt_md_cleanup(struct", 1)[0]
    md_ordered = [
        "fdrt_lease_destroy(s, &s->lease.h, s->lease.h.revoke_token)",
        "fdrt_frame_put(&d->shared)",
        "fdrt_frame_put(&d->prog)",
        "fdrt_cleanup(s)",
    ]
    md_pos = -1
    for needle_text in md_ordered:
        next_pos = md_cleanup.find(needle_text, md_pos + 1)
        if next_pos < 0:
            fail(f"multi-domain cleanup missing or misordered {needle_text}")
        md_pos = next_pos
    if md_cleanup.index("wait_for_completion_timeout(&d->callback_done") > md_cleanup.index("fdrt_lease_destroy(s, &s->lease.h"):
        fail("hostcall callback completion is not ordered before lease destruction")
    if runtime.index("s->timer_saved_deadline = l4h_vcpus[s->cpu].timer_deadline") > runtime.index("l4h_timer_arm(s->timer_deadline)"):
        fail("runtime probe does not save the Linux vCPU deadline before overwriting it")
    init = runtime.split("static int __init fdrt_init", 1)[1].split("static void __exit", 1)[0]
    if "s->u.sc_vcpu = -1" not in init:
        fail("runtime init does not initialize scheduling ownership")
    if init.index("s->u.sc_vcpu = -1") > init.index("err = fdrt_prepare_context(s, l4h_this_vcpu_id(), true)"):
        fail("runtime scheduling ownership is initialized too late")
    if re.search(r"\bseL4_", runtime):
        fail("runtime probe uses direct libsel4 calls")

    harness = (ROOT / "tests/x86_64/run-l4h-real-probe.sh").read_text()
    need(harness, "L4H_DOM0_VCPUS=3", "real harness does not provision a control vCPU plus two foreign dom0 vCPUs")
    for phrase in [
        "l4h-upstream-patches", "git -C \"$src\" reset --hard -q \"$pin\"",
        "git -C \"$src\" apply --check", "foreign bit preserved across generic poll",
    ]:
        need(harness, phrase, f"real harness missing overlay validation {phrase}")
    patch = (ROOT / "tests/x86_64/l4h-upstream-patches/0001-preserve-foreign-notification-bits.patch").read_text()
    for phrase in [
        "guest/provider/events.c", "unsigned long word, foreign",
        "L4H_BADGE_TIMER | L4H_BADGE_IPI | L4H_BADGE_EVENT",
        "__atomic_or_fetch(&v->evt->reserved[L4H_EVENT_FOREIGN_PENDING], foreign",
        "l4h_foreign_events_collect", "__atomic_fetch_and(&v->ntfn_pending, ~mask",
        "l4h_foreign_collect_bits", "L4H_BADGE_FOREIGN_MASK",
        "L4H_EVENT_FOREIGN_PENDING", "reserved[L4H_EVENT_FOREIGN_PENDING]",
        "unsigned long l4h_foreign_events_collect(unsigned long mask);",
        "EXPORT_SYMBOL_GPL(l4h_foreign_events_collect)",
        "L4H_PROVIDER_OP(unsigned long, l4h_foreign_events_collect",
        "L4H_EVENT_FOREIGN_OWNERS", "l4h_foreign_events_claim", "l4h_foreign_events_release",
        "l4h_foreign_events_collect_owned", "EXPORT_SYMBOL_GPL(l4h_foreign_events_claim)",
        "EXPORT_SYMBOL_GPL(l4h_foreign_events_release)", "EXPORT_SYMBOL_GPL(l4h_foreign_events_collect_owned)",
        "L4H_PROVIDER_OP(int, l4h_foreign_events_claim", "L4H_PROVIDER_OP(int, l4h_foreign_events_release",
        "L4H_PROVIDER_OP(int, l4h_foreign_events_collect_owned", "guest/provider/cpu.c",
        "__atomic_store_n(&v->evt->reserved[L4H_EVENT_FOREIGN_OWNERS], 0",
    ]:
        need(patch, phrase, f"foreign-preservation overlay missing {phrase}")
    with tempfile.TemporaryDirectory() as td:
        for rel in [
            "guest/provider/events.c", "guest/provider/cpu.c", "guest/linux/arch/l4h/kernel/ksyms.c",
            "include/l4h/abi.h", "include/l4h/guest.h", "include/l4h/provider-ops.h",
        ]:
            base = subprocess.run(
                ["git", "-C", str(src), "show", f"{PIN}:{rel}"],
                check=True, capture_output=True, text=True,
            ).stdout
            target = pathlib.Path(td) / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(base)
        patch_path = ROOT / "tests/x86_64/l4h-upstream-patches/0001-preserve-foreign-notification-bits.patch"
        applied = subprocess.run(
            ["git", "apply", "--check", str(patch_path)],
            cwd=td, capture_output=True, text=True,
        )
        if applied.returncode:
            fail(f"foreign-preservation overlay does not apply to pinned base: {applied.stderr.strip()}")
        applied = subprocess.run(["git", "apply", str(patch_path)], cwd=td, capture_output=True, text=True)
        if applied.returncode:
            fail(f"foreign-preservation overlay apply failed after check: {applied.stderr.strip()}")
        pathlib.Path(td, "layout_check.c").write_text(
            "#include <stddef.h>\n#include \"include/l4h/abi.h\"\n"
            "_Static_assert(sizeof(((struct l4h_event_page *)0)->pending) == 64, \"pending words\");\n"
            "_Static_assert(offsetof(struct l4h_event_page, reserved) == 112, \"reserved offset\");\n"
            "_Static_assert(offsetof(struct l4h_event_page, reserved[L4H_EVENT_FOREIGN_PENDING]) == 112, \"foreign pending offset\");\n"
            "_Static_assert(offsetof(struct l4h_event_page, reserved[L4H_EVENT_FOREIGN_OWNERS]) == 120, \"foreign owners offset\");\n"
            "_Static_assert(sizeof(((struct l4h_event_page *)0)->reserved[L4H_EVENT_FOREIGN_OWNERS]) == 8, \"owner word size\");\n"
        )
        layout = subprocess.run(
            ["gcc", "-fsyntax-only", "-std=gnu11", "-I", td, "layout_check.c"],
            cwd=td, capture_output=True, text=True,
        )
        if layout.returncode:
            fail(f"real applied event-page layout assertion failed: {layout.stderr.strip()}")
        abi_applied = pathlib.Path(td, "include/l4h/abi.h").read_text()
        need(abi_applied, "#define L4H_EVENT_FOREIGN_PENDING 0", "applied real foreign pending index missing")
        need(abi_applied, "#define L4H_EVENT_FOREIGN_OWNERS 1", "applied real foreign owners index missing")
        host_rust = subprocess.run(
            ["git", "-C", str(src), "show", f"{PIN}:host/l4h-abi/src/lib.rs"],
            check=True, capture_output=True, text=True,
        ).stdout
        need(host_rust, "pub reserved: [u64; 2],", "Rust EventPage reserved layout evidence missing")
        guest_events_base = subprocess.run(
            ["git", "-C", str(src), "show", f"{PIN}:guest/provider/events.c"],
            check=True, capture_output=True, text=True,
        ).stdout
        if "reserved[" in guest_events_base:
            fail("pinned provider already writes event-page reserved words")
        host_guest = subprocess.run(
            ["git", "-C", str(src), "show", f"{PIN}:host/l4h-vmmgr/src/guest.rs"],
            check=True, capture_output=True, text=True,
        ).stdout
        if "reserved[" in host_guest:
            fail("pinned host guest manager writes event-page reserved words")
        names = subprocess.run(
            ["git", "-C", str(src), "ls-tree", "-r", "--name-only", PIN, "host", "guest", "include"],
            check=True, capture_output=True, text=True,
        ).stdout.splitlines()
        for rel in names:
            if rel.endswith((".patch", ".ld", ".lds")) or not (rel.startswith("host/") or rel.startswith("guest/provider/")):
                continue
            text = subprocess.run(
                ["git", "-C", str(src), "show", f"{PIN}:{rel}"],
                check=True, capture_output=True, text=True,
            ).stdout
            if not re.search(r"event_page|EventPage|l4h_event_page", text):
                continue
            if rel in {"include/l4h/abi.h", "host/l4h-abi/src/lib.rs"}:
                continue
            for line in text.splitlines():
                if re.search(r"reserved\s*\[", line):
                    fail(f"pinned event-page user writes reserved words in {rel}")
    need(harness, "grep -aq \"FDRT: FAIL\"", "real harness does not reject probe failure markers")
    need(harness, "WARNING:|use-after-free|refcount_t:", "real harness does not reject kernel warning evidence")
    need(harness, "rm -f build/qemu.log", "real harness does not remove stale QEMU evidence")
    need(harness, "init runtime complete|FAIL runtime insmod", "real harness does not stop at a terminal init marker")
    init = (ROOT / "tests/x86_64/l4h-foreign-domain/init-fdrt").read_text()
    need(init, "FDRT: init runtime complete", "dom0 init lacks terminal runtime completion marker")
    need(user_asm, "addq\t%rcx, %rdi", "user probe does not prove the faulting load resumed")
    need(user_asm, "movq\t$1, 8(%r13)", "user probe does not write the spinning rendezvous")
    need(user_asm, "fdrt_user_spin_end:", "user probe does not delimit the spin loop")
    need(user_asm, "fdrt_user_spin_only_loop:", "user probe lacks multi-domain spin loop")
    need(user_asm, "fdrt_user_spin_only_end:", "user probe does not delimit the multi-domain spin loop")
    need(user_asm, "movq\t$1, %rcx", "user fault write lacks nonzero sentinel")
    need(user_asm, "decq\t%rcx", "user fault proof does not distinguish a skipped write")
    need(user_asm, "movq	80(%r13), %rdi", "user probe lacks per-domain exit magic")
    need(user_asm, "cmpq	$2, %r12", "user probe lacks controlled fatal-fault branch")
    need(user_asm, "je	fdrt_user_ud2_fault", "user probe fatal-fault branch is not controlled")
    for phrase in [
        "rdfsbase %r8", "rdgsbase %r9", "wrfsbase %r8", "wrgsbase %r9",
        "movq\t%xmm0, %r8", "movq\t%rax, %xmm1", "cpuid", "fdrt_user_nofsgs",
        "ud2", "incq\t64(%r13)",
    ]:
        need(user_asm, phrase, f"user probe missing machine-ABI evidence {phrase}")
    need(harness, "FDRT: fpu PASS", "real harness does not require FPU proof")
    need(harness, "FDRT: fsgs PASS", "real harness does not require fs/gs proof")
    need(harness, "FDRT: foreign claim/collision/release/reclaim PASS", "real harness does not require ownership lifecycle proof")
    need(harness, "FDRT: foreign wrong-owner/non-owner rejected", "real harness does not require wrong-owner negative proof")
    need(harness, "FDRT: foreign invalid input rejected", "real harness does not require invalid-input negative proof")
    need(harness, "FDRT: foreign legacy unclaimed compatibility PASS", "real harness does not require legacy unclaimed compatibility proof")
    need(harness, "FDRT: foreign multi-bit all-or-none PASS", "real harness does not require multi-bit all-or-none proof")
    need(harness, "FDRT: foreign same-bit vCPU isolation PASS", "real harness does not require same-bit vCPU isolation proof")
    need(harness, "FDRT: timer PASS", "real harness does not require timer proof")
    need(harness, "FDRT: user exception PASS", "real harness does not require user exception proof")
    need(harness, "FDRT: multi-domain lifecycle stress PASS", "real harness does not require lifecycle stress proof")
    need(harness, "FDRT: multi-domain vspace capacity PASS", "real harness does not require VSpace capacity proof")
    need(harness, "FDRT: multi-domain preempted cancel PASS", "real harness does not require preempted-cancel proof")
    need(harness, "FDRT: multi-domain rollback PASS", "real harness does not require rollback proof")
    need(harness, "FDRT: multi-domain concurrency PASS", "real harness does not require concurrency proof")
    need(harness, "FDRT: aggregate activation rollback PASS", "real harness does not require aggregate activation rollback proof")
    need(harness, "FDRT: aggregate multi-context quorum PASS", "real harness does not require multi-context quorum proof")
    need(harness, "FDRT: inactive foreign retention/coalescing PASS", "real harness does not require inactive foreign-event retention proof")
    need(harness, "FDRT: hostcall cancel callback-before-cleanup PASS", "real harness does not require hostcall cleanup ordering proof")
    need(harness, "FDRT: queued fault cancel/destroy PASS", "real harness does not require queued-fault destroy proof")
    need(harness, "FDRT: concurrent stop/resume/destroy PASS", "real harness does not require concurrent lifecycle-operation proof")
    need(harness, "FDRT: multi-domain PASS", "real harness does not require multi-domain completion")
    compile_check()
    validator_source = pathlib.Path(__file__).read_text()
    need(validator_source, "L4H_OBJ_TCB = 1, L4H_OBJ_ENDPOINT = 2, L4H_OBJ_NOTIFICATION = 3", "stub object constants differ from pin")
    need(probe, "L4H_OBJ_ENDPOINT", "probe endpoint constant reference missing")
    print("constants=pin-match L4H_OBJ_TCB=1 L4H_OBJ_ENDPOINT=2 L4H_OBJ_REPLY=6 L4H_RIGHTS_ALL=15 L4H_RIGHT_WRITE=1")
    print(f"L4H_FOREIGN_DOMAIN_PROBE_PASS pin={PIN}")
    print("gaps=independent-vspace-ownership,scheduling-priority,production-cross-vcpu-ipi-semantics,shared-timer-ownership,stable-machine-abi,production-concurrent-fki,xnu,production,physical-host")


if __name__ == "__main__":
    main()

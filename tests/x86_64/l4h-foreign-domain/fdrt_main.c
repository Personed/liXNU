// SPDX-License-Identifier: GPL-2.0-only
/*
 * x86_64 L4H synthetic foreign-domain runtime probe.
 *
 * Uses only module-visible L4H provider exports. This is a synthetic runtime
 * harness, not XNU integration and not a complete foreign-kernel-domain API.
 */
#include <linux/atomic.h>
#include <linux/cpu.h>
#include <linux/delay.h>
#include <linux/gfp.h>
#include <linux/kthread.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/preempt.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <asm/processor.h>
#include <l4h_sys.h>
#include <l4h_caps.h>
#include <l4h_vspace.h>
#include <l4h/provider-registers.h>

#define FDRT_MAX_OBJS 48
#define FDRT_MAX_SLOTS 8
#define FDRT_GP_WORDS 37
#define FDRT_USER_VA 0x400000ul
#define FDRT_FAULT_VA 0x500000ul
#define FDRT_SHARED_VA 0x600000ul
#define FDRT_USER_SP 0x7f0000000000ul
#define FDRT_USER_RFLAGS 0x202ul
#define FDRT_SYS_GETPID 39ul
#define FDRT_SYS_EXIT 60ul
#define FDRT_GETPID_RESULT 777ul

#define L4H_TCB_FLAG_FPU_DISABLED 1UL
#define L4H_TCB_FLAG_TRAP_SYSCALLS 2UL

extern char fdrt_user_prog[], fdrt_user_after_getpid[], fdrt_user_spin[], fdrt_user_spin_end[], fdrt_user_end[];

struct fdrt_frame {
	struct l4h_obj obj;
	void *kva;
	unsigned long kmap_slot;
	bool user_mapped;
};

struct fdrt_state {
	struct l4h_obj objs[FDRT_MAX_OBJS];
	unsigned long slots[FDRT_MAX_SLOTS];
	bool slot_filled[FDRT_MAX_SLOTS];
	unsigned int nr_objs;
	unsigned int nr_slots;
	unsigned long vspace;
	struct l4h_uctx u;
	int cpu;
	struct task_struct *signaler;
	atomic_t signal_arm;
	atomic_t signal_sent;
	int signal_cpu;
	volatile unsigned long *shared_words;
	volatile unsigned long signal_seq;
	volatile unsigned long signal_counter;
	volatile unsigned long signal_counter_seq;
	bool preempt_seen;
};

static unsigned long fdrt_obj(struct fdrt_state *s, int type)
{
	if (s->nr_objs == FDRT_MAX_OBJS ||
	    l4h_obj_alloc(type, 0, &s->objs[s->nr_objs]))
		return 0;
	return s->objs[s->nr_objs++].cptr;
}

static unsigned long fdrt_slot(struct fdrt_state *s)
{
	unsigned long slot;

	if (s->nr_slots == FDRT_MAX_SLOTS || !(slot = l4h_slot_alloc()))
		return 0;
	s->slot_filled[s->nr_slots] = false;
	s->slots[s->nr_slots++] = slot;
	return slot;
}

static int fdrt_frame_get(struct fdrt_frame *f)
{
	memset(f, 0, sizeof(*f));
	if (l4h_obj_alloc(L4H_OBJ_FRAME, 0, &f->obj))
		return -ENOMEM;
	f->kva = l4h_kernel_va_get(PAGE_SIZE);
	if (f->kva)
		f->kmap_slot = l4h_kernel_map_frame(f->obj.cptr, (unsigned long)f->kva);
	if (!f->kva || !f->kmap_slot) {
		if (f->kmap_slot)
			l4h_slot_delete(f->kmap_slot);
		if (f->kva)
			l4h_kernel_va_put(f->kva);
		l4h_obj_free(&f->obj);
		memset(f, 0, sizeof(*f));
		return -ENOMEM;
	}
	memset(f->kva, 0, PAGE_SIZE);
	return 0;
}

static void fdrt_frame_put(struct fdrt_frame *f)
{
	if (!f->obj.cptr)
		return;
	if (f->user_mapped)
		l4h_page_unmap(f->obj.cptr);
	if (f->kmap_slot)
		l4h_slot_delete(f->kmap_slot);
	if (f->kva)
		l4h_kernel_va_put(f->kva);
	l4h_obj_free(&f->obj);
	memset(f, 0, sizeof(*f));
}

static void fdrt_cleanup(struct fdrt_state *s)
{
	while (s->nr_slots) {
		s->nr_slots--;
		if (s->slot_filled[s->nr_slots])
			l4h_slot_delete(s->slots[s->nr_slots]);
		else
			l4h_slot_free(s->slots[s->nr_slots]);
	}
	while (s->nr_objs)
		l4h_obj_free(&s->objs[--s->nr_objs]);
	if (s->vspace) {
		l4h_vspace_put(s->vspace);
		s->vspace = 0;
	}
}


static int fdrt_signal_thread(void *data)
{
	struct fdrt_state *s = data;

	while (!kthread_should_stop() && !atomic_read(&s->signal_arm))
		msleep(1);
	while (!kthread_should_stop() &&
	       (!atomic_read(&s->signal_arm) || !READ_ONCE(s->shared_words[1])))
		msleep(1);
	for (unsigned long seq = 1;
	     !kthread_should_stop() && !READ_ONCE(s->shared_words[0]); seq++) {
		WRITE_ONCE(s->signal_seq, seq);
		s->signal_cpu = l4h_this_vcpu_id();
		atomic_set(&s->signal_sent, 1);
		l4h_signal(L4H_CPTR(L4H_SLOT_VCPU(s->cpu) + L4H_VCPU_IPI));
		WRITE_ONCE(s->signal_counter, READ_ONCE(s->shared_words[2]));
		WRITE_ONCE(s->signal_counter_seq, seq);
		for (int wait = 0; wait < 20 &&
		     !kthread_should_stop() && !READ_ONCE(s->shared_words[0]) &&
		     READ_ONCE(s->shared_words[3]) != seq; wait++)
			msleep(1);
	}
	return 0;
}

static const int fdrt_pt_level_obj[L4H_NR_PT_LEVELS] = {
	L4H_OBJ_PT, L4H_OBJ_PD, L4H_OBJ_PDPT,
};

static int fdrt_add_table(struct fdrt_state *s, int level, unsigned long va)
{
	unsigned long table;
	int err;

	if (level >= L4H_NR_PT_LEVELS)
		return -EINVAL;
	table = fdrt_obj(s, fdrt_pt_level_obj[level]);
	if (!table)
		return -ENOMEM;
	for (;;) {
		err = l4h_pt_map(fdrt_pt_level_obj[level], table, s->vspace, va);
		if (err != L4H_ERR_FAILED_LOOKUP)
			break;
		err = fdrt_add_table(s, level + 1, va);
		if (err)
			return err;
	}
	/* DELETE_FIRST means the needed table already exists. The duplicate
	 * object stays in the rollback list and is freed with the probe. */
	if (err == L4H_ERR_DELETE_FIRST)
		return 0;
	return err ? -EIO : 0;
}

static int fdrt_map_frame(struct fdrt_state *s, struct fdrt_frame *f,
			  unsigned long va, int prot)
{
	int err;

	for (int tries = 0; tries < 5; tries++) {
		err = l4h_page_map(f->obj.cptr, s->vspace, va, prot);
		if (!err) {
			f->user_mapped = true;
			return 0;
		}
		if (err != L4H_ERR_FAILED_LOOKUP)
			return -EIO;
		err = fdrt_add_table(s, 0, va);
		if (err)
			return err;
	}
	return -EIO;
}

static int fdrt_expect_syscall(struct fdrt_state *s, unsigned long *gp,
			       unsigned long nr, unsigned long arg0,
			       unsigned long expected_ip, const char *what)
{
	if (s->u.stop != L4H_STOP_SYSCALL || gp[L4H_GP_AX] != nr ||
	    (arg0 != ULONG_MAX && gp[L4H_GP_DI] != arg0) ||
	    (expected_ip && gp[L4H_GP_IP] != expected_ip)) {
		pr_err("FDRT: FAIL %s stop=%d ax=%lx di=%lx ip=%lx\n", what,
		       s->u.stop, gp[L4H_GP_AX], gp[L4H_GP_DI], gp[L4H_GP_IP]);
		return -EIO;
	}
	return 0;
}

static void fdrt_clear_badges(struct fdrt_state *s, unsigned long badges)
{
	__atomic_and_fetch(&l4h_vcpus[s->cpu].ntfn_pending, ~badges,
			   __ATOMIC_ACQ_REL);
}

static int fdrt_run_loop(struct fdrt_state *s, struct fdrt_frame *zero,
			 unsigned long after_getpid, unsigned long spin_start,
			 unsigned long spin_end)
{
	unsigned long gp[FDRT_GP_WORDS] = { 0 };
	int err, stage = 0;

	gp[L4H_GP_SP] = FDRT_USER_SP;
	gp[L4H_GP_IP] = FDRT_USER_VA;
	gp[L4H_GP_EFLAGS] = FDRT_USER_RFLAGS;
	l4h_user_mark_dirty(&s->u, 1);

	for (int iter = 0; iter < 1024; iter++) {
		l4h_user_run(&s->u, gp, 1);
		if (s->u.stop == L4H_STOP_INTERRUPT) {
			unsigned long pending = READ_ONCE(l4h_vcpus[s->cpu].ntfn_pending);

			if (!(pending & L4H_BADGE_IPI)) {
				pr_info("FDRT: local interrupt ignored pending=%lx\n", pending);
				fdrt_clear_badges(s, L4H_BADGE_TIMER);
				continue;
			}
			if (!atomic_read(&s->signal_sent) ||
			    READ_ONCE(l4h_vcpus[s->cpu].ipi_pending) ||
			    s->signal_cpu == s->cpu || s->u.state != L4H_UCTX_PREEMPTED) {
				pr_err("FDRT: FAIL non-probe IPI state=%d pending=%lx reasons=%lx sent=%d\n",
				       s->u.state, pending, READ_ONCE(l4h_vcpus[s->cpu].ipi_pending),
				       atomic_read(&s->signal_sent));
				return -EIO;
			}
			if (!s->preempt_seen) {
				unsigned long seq = READ_ONCE(s->signal_seq);
				bool counter_ready = false;
				bool in_spin, advanced;

				for (int wait = 0; wait < 1000; wait++) {
					if (READ_ONCE(s->signal_counter_seq) == seq) {
						counter_ready = true;
						break;
					}
					udelay(1);
				}
				in_spin = gp[L4H_GP_IP] >= spin_start && gp[L4H_GP_IP] < spin_end;
				advanced = counter_ready &&
					   READ_ONCE(s->shared_words[2]) != READ_ONCE(s->signal_counter);
				if (in_spin && advanced) {
					s->preempt_seen = true;
					WRITE_ONCE(s->shared_words[0], 1UL);
					pr_info("FDRT: cross-vcpu preempt PASS\n");
				} else {
					WRITE_ONCE(s->shared_words[3], seq);
					pr_info("FDRT: unproven IPI retry ip=%lx spin=%lx-%lx ready=%d advanced=%d\n",
						gp[L4H_GP_IP], spin_start, spin_end, counter_ready, advanced);
				}
			}
			fdrt_clear_badges(s, L4H_BADGE_TIMER | L4H_BADGE_IPI);
			continue;
		}
		switch (stage) {
		case 0:
			err = fdrt_expect_syscall(s, gp, FDRT_SYS_GETPID, ULONG_MAX,
						  after_getpid, "initial syscall");
			if (err)
				return err;
			if (gp[L4H_GP_DX] != ULONG_MAX) {
				pr_err("FDRT: FAIL syscall rdx=%lx\n", gp[L4H_GP_DX]);
				return -EIO;
			}
			gp[L4H_GP_AX] = FDRT_GETPID_RESULT;
			l4h_user_mark_dirty(&s->u, 0);
			atomic_set(&s->signal_arm, 1);
			stage = 1;
			break;
		case 1:
			if (s->u.stop != L4H_STOP_PAGEFAULT ||
			    s->u.fault_addr != FDRT_FAULT_VA) {
				pr_err("FDRT: FAIL page fault stop=%d addr=%lx ip=%lx code=%lx\n",
				       s->u.stop, s->u.fault_addr, s->u.fault_ip,
				       s->u.fault_code);
				return -EIO;
			}
			err = fdrt_map_frame(s, zero, FDRT_FAULT_VA, L4H_PROT_READ);
			if (err)
				return err;
			stage = 2;
			break;
		case 2:
			if (!s->preempt_seen) {
				pr_err("FDRT: FAIL missing cross-vcpu preempt\n");
				return -EIO;
			}
			err = fdrt_expect_syscall(s, gp, FDRT_SYS_EXIT, FDRT_GETPID_RESULT,
						  0, "post-fault exit");
			if (err)
				return err;
			pr_info("FDRT: syscall/fault/resume PASS\n");
			return 0;
		}
	}
	pr_err("FDRT: FAIL event loop did not reach exit stage=%d\n", stage);
	return -EIO;
}

static int fdrt_prepare_context(struct fdrt_state *s)
{
	unsigned long flags_endpoint;
	int err;

	s->cpu = l4h_this_vcpu_id();
	if (l4h_vcpus[s->cpu].sc_owner)
		l4h_user_deschedule(l4h_vcpus[s->cpu].sc_owner);
	s->u.tcb = fdrt_obj(s, L4H_OBJ_TCB);
	s->u.reply = fdrt_obj(s, L4H_OBJ_REPLY);
	if (!s->u.tcb || !s->u.reply)
		return -ENOMEM;
	s->u.fault_ep = fdrt_slot(s);
	if (!s->u.fault_ep)
		return -ENOMEM;
	s->u.badge = l4h_uctx_alloc_badge();
	if (!s->u.badge)
		return -EINVAL;
	flags_endpoint = L4H_SLOT_VCPU(s->cpu) + L4H_VCPU_EP;
	err = l4h_cnode_mint(s->u.fault_ep, 64, flags_endpoint, L4H_ROOT_DEPTH,
			     L4H_RIGHTS_ALL, s->u.badge);
	if (err)
		return -EIO;
	/* The mint above filled the last tracked slot. */
	s->slot_filled[s->nr_slots - 1] = true;
	err = l4h_tcb_set_flags(s->u.tcb, L4H_TCB_FLAG_FPU_DISABLED,
				L4H_TCB_FLAG_TRAP_SYSCALLS);
	if (err)
		return -EIO;
	s->u.fault_ep_vcpu = s->cpu;
	s->u.sc_vcpu = -1;
	return 0;
}

static int __init fdrt_init(void)
{
	struct fdrt_frame prog = { 0 }, zero = { 0 }, shared = { 0 };
	struct fdrt_state *s;
	unsigned long after_getpid;
	int err;

	s = kzalloc(sizeof(*s), GFP_KERNEL);
	if (s) {
		s->u.fault_ep_vcpu = -1;
		s->u.sc_vcpu = -1;
		s->signal_cpu = -1;
	}
	if (!s) {
		err = -ENOMEM;
		goto out_no_state;
	}
	err = fdrt_frame_get(&prog);
	if (!err)
		err = fdrt_frame_get(&zero);
	if (!err)
		err = fdrt_frame_get(&shared);
	if (err)
		goto out;
	s->shared_words = shared.kva;
	memcpy(prog.kva, fdrt_user_prog, fdrt_user_end - fdrt_user_prog);
	after_getpid = FDRT_USER_VA + (fdrt_user_after_getpid - fdrt_user_prog);

	s->vspace = l4h_vspace_get();
	if (!s->vspace) {
		err = -ENOMEM;
		goto out;
	}
	err = fdrt_map_frame(s, &prog, FDRT_USER_VA, L4H_PROT_READ | L4H_PROT_EXEC);
	if (!err)
		err = fdrt_map_frame(s, &shared, FDRT_SHARED_VA, L4H_PROT_READ | L4H_PROT_WRITE);
	if (err)
		goto out;
	s->u.vspace = s->vspace;
	s->u.state = L4H_UCTX_FRESH;
	s->u.regs_valid = 1;

	s->signaler = kthread_create(fdrt_signal_thread, s, "fdrt_signal");
	if (IS_ERR(s->signaler)) {
		err = PTR_ERR(s->signaler);
		s->signaler = NULL;
		goto out;
	}

	preempt_disable();
	err = fdrt_prepare_context(s);
	if (!err) {
		int other = -1, c;

		for_each_online_cpu(c) {
			if (c != s->cpu) {
				other = c;
				break;
			}
		}
		if (other < 0)
			err = -ENODEV;
		else {
			kthread_bind(s->signaler, other);
			wake_up_process(s->signaler);
		}
	}
	if (!err && l4h_tcb_configure_user(s->u.tcb, l4h_empty_cnode_cptr(), s->vspace))
		err = -EIO;
	if (!err)
		err = fdrt_run_loop(s, &zero, after_getpid,
					 FDRT_USER_VA + (fdrt_user_spin - fdrt_user_prog),
					 FDRT_USER_VA + (fdrt_user_spin_end - fdrt_user_prog));
	if (s->u.tcb)
		l4h_tcb_suspend(s->u.tcb);
	if (s->u.sc_vcpu >= 0)
		l4h_user_deschedule(&s->u);
	preempt_enable();
	if (s->signaler)
		kthread_stop(s->signaler);

out:
	fdrt_frame_put(&shared);
	fdrt_frame_put(&zero);
	fdrt_frame_put(&prog);
	fdrt_cleanup(s);
	kfree(s);
out_no_state:
	if (err)
		pr_err("FDRT: FAIL closed err=%d\n", err);
	else
		pr_info("FDRT: PASS\n");
	return err;
}

static void __exit fdrt_exit(void)
{
	pr_info("FDRT: unloaded\n");
}

module_init(fdrt_init);
module_exit(fdrt_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("x86_64 L4H synthetic foreign-domain runtime probe");

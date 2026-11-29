// SPDX-License-Identifier: GPL-2.0-only
/*
 * x86_64 L4H synthetic foreign-domain runtime probe.
 *
 * Uses only module-visible L4H provider exports. This is a synthetic runtime
 * harness, not XNU integration and not a complete foreign-kernel-domain API.
 */
#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/cpu.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/gfp.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/preempt.h>
#include <linux/sched.h>
#include <linux/smp.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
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
#define FDRT_SYS_NOFSGS 999ul
#define FDRT_SUPERVISOR_FS 0x601000ul
#define FDRT_SUPERVISOR_GS 0x602000ul
#define FDRT_USER_FS 0x603000ul
#define FDRT_USER_GS 0x604000ul
#define FDRT_GP_FS_BASE 21
#define FDRT_GP_GS_BASE 22
#define FDRT_FPU_XSAVE_SIZE 832ul
#define FDRT_XSAVE_FCW 0
#define FDRT_XSAVE_MXCSR 24
#define FDRT_XSAVE_XMM0 160
#define FDRT_XSAVE_XMM1 176
#define FDRT_XSAVE_XSTATE_BV 512
#define FDRT_XMM0_LOW 0x464452545f535550ull
#define FDRT_XMM1_LOW 0x1122334455667788ull
#define FDRT_X87_FCW_SUPERVISOR 0x027ful
#define FDRT_X87_FCW_USER 0x037eul
#define FDRT_UD2_AX 0x4644525445584158ul
#define FDRT_UD2_DI 0x4644525445584449ul
#define FDRT_TIMER_DELTA 1000000ull
#define FDRT_MD_MAGIC0 0x4d44305132545553ull
#define FDRT_MD_MAGIC1 0x4d44315232545553ull
#define FDRT_ERR_INJECTED (-12345)
#define FDRT_MD_TIMEOUT msecs_to_jiffies(5000)
#define FDRT_MD_LIFECYCLE_CYCLES 8
#define FDRT_MD_INJECT_ROUNDS 2
#define FDRT_MD_CANCEL_CYCLES 4
#define FDRT_MD_FOREIGN_BADGE_SHIFT 32
#define FDRT_MD_FOREIGN_BADGE(id) (1ull << (FDRT_MD_FOREIGN_BADGE_SHIFT + (id)))
#define FDRT_SD_FOREIGN_BADGE (1ull << 34)
#define FDRT_MD_FOREIGN_OWNER(id) ((unsigned long)(id) + 1)
#define FDRT_SD_FOREIGN_OWNER 3ul
#define FDRT_FOREIGN_WRONG_OWNER 0xfful
#define FDRT_NEG_BIT0 (1ull << 35)
#define FDRT_NEG_BIT1 (1ull << 36)
#define FDRT_NEG_MASK (FDRT_NEG_BIT0 | FDRT_NEG_BIT1)
#define FDRT_NEG_OWNER 4ul
#define FDRT_NEG_OTHER 5ul
#define FDRT_ISO_FOREIGN_BADGE (1ull << 37)
#define FDRT_ISO_OWNER(id) (0x20ul + (id))

#define L4H_TCB_FLAG_FPU_DISABLED 1UL
#define L4H_TCB_FLAG_TRAP_SYSCALLS 2UL

extern char fdrt_user_prog[], fdrt_user_after_getpid[], fdrt_user_abi_sync[], fdrt_user_spin[];
extern char fdrt_user_spin_end[];
extern char fdrt_user_spin_only[], fdrt_user_spin_only_loop[], fdrt_user_spin_only_end[];
extern char fdrt_user_ud2[], fdrt_user_ud2_fault[], fdrt_user_end[];

struct fdrt_frame {
	struct l4h_obj obj;
	void *kva;
	unsigned long kmap_slot;
	bool user_mapped;
};

#define FDRT_LEASE_EMPTY 0
#define FDRT_LEASE_CONFIGURED 1
#define FDRT_LEASE_RUNNING 2
#define FDRT_LEASE_STOPPED 3
#define FDRT_LEASE_TEARDOWN 4
#define FDRT_LEASE_RELEASED 5
#define FDRT_LEASE_QUOTA_SINGLE 1

struct fdrt_lease_handle {
	unsigned int lease_id;
	unsigned int generation;
	unsigned int owner_token;
	unsigned int revoke_token;
	unsigned int quota_class;
};

#define FDRT_LEASE_MAX_FRAMES 8

struct fdrt_lease {
	struct fdrt_lease_handle h;
	unsigned long root;
	unsigned int state;
	unsigned int active_contexts;
	unsigned int mappings;
	bool context_present;
	bool context_running;
	bool context_stopped;
	bool context_regs_synced;
	unsigned int context_stop;
	struct l4h_uctx *uctx;
	struct fdrt_frame *frames[FDRT_LEASE_MAX_FRAMES];
	unsigned int nr_frames;
	bool revoked;
	bool released;
};

static atomic_t fdrt_lease_next_id = ATOMIC_INIT(0);
static atomic_t fdrt_lease_next_generation = ATOMIC_INIT(0x100);
static atomic_t fdrt_lease_next_token = ATOMIC_INIT(0x2000);
static atomic_t fdrt_md_order_next = ATOMIC_INIT(0);


struct fdrt_state {
	struct l4h_obj objs[FDRT_MAX_OBJS];
	unsigned long slots[FDRT_MAX_SLOTS];
	bool slot_filled[FDRT_MAX_SLOTS];
	unsigned int nr_objs;
	unsigned int nr_slots;
	unsigned long vspace;
	unsigned long foreign_signal;
	unsigned long foreign_owner;
	bool foreign_claimed;
	bool foreign_isolation_test;
	struct l4h_uctx u;
	int cpu;
	struct task_struct *signaler;
	atomic_t signal_arm;
	atomic_t signal_sent;
	int signal_cpu;
	spinlock_t signal_lock;
	volatile unsigned long *shared_words;
	bool preempt_seen;
	bool foreign_poll_tested;
	bool shared_flush_test;
	bool shared_flush_seen;
	bool timer_armed;
	bool timer_seen;
	unsigned long long timer_saved_deadline;
	unsigned long long timer_deadline;
	void *fpu;
	unsigned long fpu_size;
	struct fdrt_lease lease;
};

static bool fdrt_lease_match(struct fdrt_lease *lease, const struct fdrt_lease_handle *h)
{
	return lease->h.lease_id == h->lease_id &&
	       lease->h.generation == h->generation &&
	       lease->h.owner_token == h->owner_token &&
	       lease->h.revoke_token == h->revoke_token &&
	       lease->h.quota_class == h->quota_class;
}

static int fdrt_lease_check(struct fdrt_state *s, const struct fdrt_lease_handle *h)
{
	if (!h || !fdrt_lease_match(&s->lease, h) || s->lease.released ||
	    s->lease.revoked || s->lease.state == FDRT_LEASE_TEARDOWN)
		return -EINVAL;
	return 0;
}

static int fdrt_lease_create(struct fdrt_state *s, unsigned int quota_class)
{
	unsigned long root;

	if (quota_class != FDRT_LEASE_QUOTA_SINGLE)
		return -EINVAL;
	if (s->lease.h.lease_id && !s->lease.released)
		return -EBUSY;
	root = l4h_vspace_get();
	if (!root)
		return -ENOMEM;
	memset(&s->lease, 0, sizeof(s->lease));
	s->lease.h = (struct fdrt_lease_handle) {
		.lease_id = atomic_inc_return(&fdrt_lease_next_id),
		.generation = atomic_inc_return(&fdrt_lease_next_generation),
		.owner_token = atomic_inc_return(&fdrt_lease_next_token),
		.revoke_token = atomic_inc_return(&fdrt_lease_next_token),
		.quota_class = quota_class,
	};
	s->lease.root = root;
	s->lease.state = FDRT_LEASE_CONFIGURED;
	s->vspace = root;
	return 0;
}

static int fdrt_lease_frame_index(struct fdrt_lease *lease, struct fdrt_frame *f)
{
	for (unsigned int i = 0; i < lease->nr_frames; i++)
		if (lease->frames[i] == f)
			return (int)i;
	return -1;
}

static int fdrt_lease_frame_add(struct fdrt_state *s, struct fdrt_frame *f)
{
	if (fdrt_lease_frame_index(&s->lease, f) >= 0)
		return 0;
	if (s->lease.nr_frames >= FDRT_LEASE_MAX_FRAMES)
		return -ENOMEM;
	s->lease.frames[s->lease.nr_frames++] = f;
	return 0;
}

static void fdrt_lease_frame_remove(struct fdrt_state *s, struct fdrt_frame *f)
{
	int i = fdrt_lease_frame_index(&s->lease, f);

	if (i < 0)
		return;
	s->lease.frames[i] = s->lease.frames[--s->lease.nr_frames];
}

static void fdrt_lease_note_stop(struct fdrt_state *s, unsigned long *gp)
{
	l4h_user_sync_regs(s->lease.uctx, gp);
	s->lease.context_running = false;
	s->lease.context_stopped = true;
	s->lease.context_regs_synced = true;
	s->lease.context_stop = s->lease.uctx->stop;
}

static int fdrt_lease_resume(struct fdrt_state *s, const struct fdrt_lease_handle *h);

static int fdrt_lease_enter(struct fdrt_state *s, const struct fdrt_lease_handle *h,
			    struct l4h_uctx *u)
{
	int err = fdrt_lease_check(s, h);

	if (err)
		return err;
	if (s->lease.active_contexts >= FDRT_LEASE_QUOTA_SINGLE ||
	    s->lease.state == FDRT_LEASE_RUNNING || s->lease.context_present ||
	    s->lease.uctx || !u || !u->tcb || !u->reply || !u->fault_ep ||
	    u->vspace != s->lease.root || u->state != L4H_UCTX_FRESH ||
	    !u->regs_valid)
		return -EINVAL;
	s->lease.uctx = u;
	s->lease.active_contexts++;
	s->lease.context_present = true;
	s->lease.context_running = true;
	s->lease.context_stopped = false;
	s->lease.context_regs_synced = false;
	s->lease.context_stop = L4H_STOP_NONE;
	s->lease.state = FDRT_LEASE_RUNNING;
	return 0;
}

static int fdrt_lease_run(struct fdrt_state *s, unsigned long *gp)
{
	int err;

	if (!s->lease.context_running)
		err = fdrt_lease_resume(s, &s->lease.h);
	else
		err = fdrt_lease_check(s, &s->lease.h);
	if (err)
		return err;
	if (!s->lease.uctx)
		return -EINVAL;
	l4h_user_run(s->lease.uctx, gp, 1);
	fdrt_lease_note_stop(s, gp);
	return 0;
}

static int fdrt_lease_stop(struct fdrt_state *s, const struct fdrt_lease_handle *h)
{
	int err = fdrt_lease_check(s, h);

	if (err)
		return err;
	if (!s->lease.active_contexts || !s->lease.context_present || !s->lease.uctx ||
	    s->lease.state != FDRT_LEASE_RUNNING || s->lease.context_running ||
	    !s->lease.context_stopped || !s->lease.context_regs_synced)
		return -EINVAL;
	if (s->fpu && s->fpu_size && l4h_fpu_read(s->lease.uctx, s->fpu, s->fpu_size))
		return -EIO;
	s->lease.state = FDRT_LEASE_STOPPED;
	return 0;
}

static int fdrt_lease_resume(struct fdrt_state *s, const struct fdrt_lease_handle *h)
{
	int err = fdrt_lease_check(s, h);

	if (err)
		return err;
	if (!s->lease.active_contexts || !s->lease.context_present || !s->lease.uctx ||
	    (s->lease.state != FDRT_LEASE_RUNNING && s->lease.state != FDRT_LEASE_STOPPED) ||
	    s->lease.context_running || !s->lease.context_stopped ||
	    !s->lease.context_regs_synced)
		return -EINVAL;
	s->lease.state = FDRT_LEASE_RUNNING;
	s->lease.context_running = true;
	s->lease.context_stopped = false;
	s->lease.context_regs_synced = false;
	return 0;
}

static int fdrt_lease_flush(struct fdrt_state *s, const struct fdrt_lease_handle *h)
{
	int err = fdrt_lease_check(s, h);

	return err ? err : l4h_vspace_flush(s->lease.root);
}

static void fdrt_lease_cleanup_objects(struct fdrt_state *s)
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
}

static int fdrt_lease_destroy(struct fdrt_state *s, const struct fdrt_lease_handle *h,
			      unsigned int revoke_token)
{
	int err = 0;

	if (!h || !fdrt_lease_match(&s->lease, h) ||
	    h->revoke_token != revoke_token || s->lease.released)
		return -EINVAL;
	if (s->lease.state == FDRT_LEASE_TEARDOWN)
		return -EBUSY;

	if (s->lease.context_present) {
		struct l4h_uctx *u = s->lease.uctx;

		if (!u && !err)
			err = -EIO;
		if (u && s->lease.context_running) {
			if (u->tcb && l4h_tcb_suspend(u->tcb) && !err)
				err = -EIO;
			if (u->sc_vcpu >= 0)
				l4h_user_deschedule(u);
			s->lease.context_running = false;
			s->lease.context_stopped = true;
		}
		if (u && u->tcb && l4h_tcb_suspend(u->tcb) && !err)
			err = -EIO;
		if (u && u->sc_vcpu >= 0)
			l4h_user_deschedule(u);
		if (u && s->fpu && s->fpu_size && s->lease.context_regs_synced &&
		    l4h_fpu_read(u, s->fpu, s->fpu_size))
			err = -EIO;
	}

	s->lease.state = FDRT_LEASE_TEARDOWN;
	s->lease.revoked = true;
	for (unsigned int i = 0; i < s->lease.nr_frames; i++) {
		struct fdrt_frame *f = s->lease.frames[i];

		if (f && f->user_mapped) {
			if (l4h_page_unmap(f->obj.cptr) && !err)
				err = -EIO;
			f->user_mapped = false;
		}
		s->lease.frames[i] = NULL;
	}
	s->lease.nr_frames = 0;
	if (l4h_vspace_flush(s->lease.root) && !err)
		err = -EIO;
	fdrt_lease_cleanup_objects(s);
	l4h_vspace_put(s->lease.root);
	s->vspace = 0;
	s->lease.released = true;
	s->lease.state = FDRT_LEASE_RELEASED;
	return err;
}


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

static int fdrt_lease_map_frame(struct fdrt_state *s, const struct fdrt_lease_handle *h,
				struct fdrt_frame *f, unsigned long va, int prot);
static int fdrt_lease_protect_frame(struct fdrt_state *s, const struct fdrt_lease_handle *h,
				    struct fdrt_frame *f, unsigned long va, int prot);
static int fdrt_lease_unmap_frame(struct fdrt_state *s, const struct fdrt_lease_handle *h,
				  struct fdrt_frame *f);

static int fdrt_lease_negative_tests(struct fdrt_state *s)
{
	struct fdrt_state *tmp;
	struct fdrt_frame frame;
	struct fdrt_lease_handle good, bad;
	int err = 0, step = 0;

	(void)s;
	tmp = kzalloc(sizeof(*tmp), GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	if (fdrt_lease_create(tmp, FDRT_LEASE_QUOTA_SINGLE)) {
		kfree(tmp);
		return -ENOMEM;
	}
	tmp->u.fault_ep_vcpu = -1;
	tmp->u.sc_vcpu = -1;
	tmp->u.vspace = tmp->lease.root;
	tmp->u.state = L4H_UCTX_FRESH;
	tmp->u.regs_valid = 1;
	tmp->u.tcb = fdrt_obj(tmp, L4H_OBJ_TCB);
	tmp->u.reply = fdrt_obj(tmp, L4H_OBJ_REPLY);
	tmp->u.fault_ep = fdrt_slot(tmp);
	if (!tmp->u.tcb || !tmp->u.reply || !tmp->u.fault_ep) {
		fdrt_lease_destroy(tmp, &tmp->lease.h, tmp->lease.h.revoke_token);
		kfree(tmp);
		return -ENOMEM;
	}
	memset(&frame, 0, sizeof(frame));
	if (fdrt_frame_get(&frame)) {
		fdrt_lease_destroy(tmp, &tmp->lease.h, tmp->lease.h.revoke_token);
		kfree(tmp);
		return -ENOMEM;
	}
	good = tmp->lease.h;
	step = 1;

	bad = good;
	bad.generation++;
	if (!fdrt_lease_flush(tmp, &bad))
		err = -EIO;
	bad = good;
	bad.owner_token++;
	if (!err && !fdrt_lease_flush(tmp, &bad))
		err = -EIO;
	if (!err && !fdrt_lease_destroy(tmp, &good, good.revoke_token + 1))
		err = -EIO;

	if (!err)
		step = 2;
	if (!err && fdrt_lease_enter(tmp, &good, &tmp->u))
		err = -EIO;
	if (!err && !fdrt_lease_enter(tmp, &good, &tmp->u))
		err = -EIO;
	if (!err && !fdrt_lease_stop(tmp, &good))
		err = -EIO;
	if (!err) {
		tmp->lease.context_running = false;
		tmp->lease.context_stopped = true;
		tmp->lease.context_regs_synced = true;
	}
	if (!err && fdrt_lease_stop(tmp, &good))
		err = -EIO;
	if (!err && fdrt_lease_resume(tmp, &good))
		err = -EIO;
	if (!err) {
		tmp->lease.context_running = false;
		tmp->lease.context_stopped = true;
		tmp->lease.context_regs_synced = true;
	}

	if (!err)
		step = 3;
	bad = good;
	bad.generation++;
	if (!err && !fdrt_lease_map_frame(tmp, &bad, &frame, FDRT_FAULT_VA,
					  L4H_PROT_READ))
		err = -EIO;
	if (!err)
		err = fdrt_lease_map_frame(tmp, &good, &frame, FDRT_FAULT_VA,
					   L4H_PROT_READ | L4H_PROT_WRITE);
	bad = good;
	bad.owner_token++;
	if (!err && !fdrt_lease_protect_frame(tmp, &bad, &frame, FDRT_FAULT_VA,
					      L4H_PROT_READ))
		err = -EIO;
	if (!err && !fdrt_lease_unmap_frame(tmp, &bad, &frame))
		err = -EIO;
	if (!err)
		err = fdrt_lease_protect_frame(tmp, &good, &frame, FDRT_FAULT_VA, L4H_PROT_READ);
	if (!err)
		err = fdrt_lease_unmap_frame(tmp, &good, &frame);
	if (!err && !fdrt_lease_protect_frame(tmp, &good, &frame, FDRT_FAULT_VA, L4H_PROT_READ))
		err = -EIO;

	if (!err)
		step = 4;
	if (!err && fdrt_lease_destroy(tmp, &good, good.revoke_token))
		err = -EIO;
	if (!err && !fdrt_lease_flush(tmp, &good))
		err = -EIO;
	if (!err && !fdrt_lease_map_frame(tmp, &good, &frame, FDRT_FAULT_VA, L4H_PROT_READ))
		err = -EIO;
	if (!err && !fdrt_lease_unmap_frame(tmp, &good, &frame))
		err = -EIO;
	if (!err && !fdrt_lease_protect_frame(tmp, &good, &frame, FDRT_FAULT_VA, L4H_PROT_READ))
		err = -EIO;
	if (!err && !fdrt_lease_enter(tmp, &good, &tmp->u))
		err = -EIO;
	if (!err && frame.user_mapped)
		err = -EIO;
	if (!err && !fdrt_lease_destroy(tmp, &good, good.revoke_token))
		err = -EIO;

	if (!err)
		step = 51;
	/* Repeated create/destroy must reset generation-scoped lease state. */
	if (!err && fdrt_lease_create(tmp, FDRT_LEASE_QUOTA_SINGLE))
		err = -EIO;
	if (!err) {
		step = 52;
		good = tmp->lease.h;
		tmp->u.vspace = tmp->lease.root;
		tmp->u.state = L4H_UCTX_FRESH;
		tmp->u.regs_valid = 1;
		tmp->u.tcb = fdrt_obj(tmp, L4H_OBJ_TCB);
		tmp->u.reply = fdrt_obj(tmp, L4H_OBJ_REPLY);
		tmp->u.fault_ep = fdrt_slot(tmp);
		if (!tmp->u.tcb || !tmp->u.reply || !tmp->u.fault_ep ||
		    fdrt_lease_enter(tmp, &good, &tmp->u))
			err = -EIO;
	}
	if (!err)
		step = 53;
	if (!err && !fdrt_lease_destroy(tmp, &good, good.revoke_token + 1))
		err = -EIO;
	if (!err && tmp->lease.state != FDRT_LEASE_RUNNING)
		err = -EIO;
	if (!err)
		step = 54;
	if (!err && fdrt_lease_destroy(tmp, &good, good.revoke_token))
		err = -EIO;
	if (!err)
		step = 55;
	if (!err && !fdrt_lease_destroy(tmp, &good, good.revoke_token))
		err = -EIO;

	if (tmp->lease.h.lease_id && !tmp->lease.released)
		fdrt_lease_destroy(tmp, &tmp->lease.h, tmp->lease.h.revoke_token);
	fdrt_frame_put(&frame);
	kfree(tmp);
	if (err) {
		pr_err("FDRT: FAIL lease negatives step=%d err=%d\n", step, err);
		return err;
	}
	pr_info("FDRT: lease token/state negatives PASS\n");
	return 0;
}


static void fdrt_cleanup(struct fdrt_state *s)
{
	if (s->lease.h.lease_id && !s->lease.released)
		fdrt_lease_destroy(s, &s->lease.h, s->lease.h.revoke_token);
	if (!s->lease.h.lease_id)
		fdrt_lease_cleanup_objects(s);
	if (s->vspace) {
		l4h_vspace_put(s->vspace);
		s->vspace = 0;
	}
}



static void fdrt_kthread_wait_stop(void);

static void fdrt_disarm_signaler(struct fdrt_state *s)
{
	unsigned long flags;

	spin_lock_irqsave(&s->signal_lock, flags);
	atomic_set(&s->signal_arm, 0);
	spin_unlock_irqrestore(&s->signal_lock, flags);
}

static int fdrt_signal_thread(void *data)
{
	struct fdrt_state *s = data;

	while (!kthread_should_stop() && !atomic_read(&s->signal_arm))
		msleep(1);
	while (!kthread_should_stop() &&
	       (!atomic_read(&s->signal_arm) || !READ_ONCE(s->shared_words[1])))
		msleep(1);
	while (!kthread_should_stop() && !READ_ONCE(s->shared_words[8]))
		msleep(1);
	if (!kthread_should_stop()) {
		unsigned long flags;

		spin_lock_irqsave(&s->signal_lock, flags);
		if (atomic_read(&s->signal_arm)) {
			s->signal_cpu = l4h_this_vcpu_id();
			atomic_set(&s->signal_sent, 1);
			l4h_signal(s->foreign_signal);
		}
		spin_unlock_irqrestore(&s->signal_lock, flags);
	}
	fdrt_kthread_wait_stop();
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

static int fdrt_lease_map_frame(struct fdrt_state *s, const struct fdrt_lease_handle *h,
				struct fdrt_frame *f, unsigned long va, int prot)
{
	int err = fdrt_lease_check(s, h);

	if (err)
		return err;
	err = fdrt_map_frame(s, f, va, prot);
	if (!err) {
		err = fdrt_lease_frame_add(s, f);
		if (err) {
			l4h_page_unmap(f->obj.cptr);
			f->user_mapped = false;
			return err;
		}
		s->lease.mappings++;
	}
	return err;
}

static int fdrt_lease_protect_frame(struct fdrt_state *s, const struct fdrt_lease_handle *h,
				    struct fdrt_frame *f, unsigned long va, int prot)
{
	int err = fdrt_lease_check(s, h);

	if (err)
		return err;
	if (fdrt_lease_frame_index(&s->lease, f) < 0)
		return -EINVAL;
	err = l4h_page_map(f->obj.cptr, s->lease.root, va, prot | L4H_PROT_DEFER_FLUSH);
	if (!err)
		err = fdrt_lease_flush(s, h);
	return err;
}

static int fdrt_lease_unmap_frame(struct fdrt_state *s, const struct fdrt_lease_handle *h,
				  struct fdrt_frame *f)
{
	int err = fdrt_lease_check(s, h);

	if (err)
		return err;
	err = l4h_page_unmap(f->obj.cptr);
	if (!err) {
		if (s->lease.mappings)
			s->lease.mappings--;
		f->user_mapped = false;
		fdrt_lease_frame_remove(s, f);
	}
	return err;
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

static unsigned long fdrt_foreign_pending_read(int cpu)
{
	struct l4h_event_page *evt = l4h_vcpus[cpu].evt;

	return evt ? READ_ONCE(evt->reserved[L4H_EVENT_FOREIGN_PENDING]) : 0;
}

static unsigned long fdrt_foreign_events_collect(struct fdrt_state *s, unsigned long mask)
{
	unsigned long out = 0, wrong = 0, legacy;

	if (!l4h_foreign_events_collect_owned(mask, FDRT_FOREIGN_WRONG_OWNER, &wrong) || wrong) {
		pr_err("FDRT: FAIL foreign wrong-owner collect cpu=%d wrong=%lx\n", s->cpu, wrong);
		return 0;
	}
	legacy = l4h_foreign_events_collect(mask);
	if (legacy) {
		pr_err("FDRT: FAIL foreign non-owner collect cpu=%d legacy=%lx\n", s->cpu, legacy);
		return 0;
	}
	pr_info("FDRT: foreign wrong-owner/non-owner rejected cpu=%d owner=%lx\n",
		s->cpu, s->foreign_owner);
	for (int i = 0; i < 16 && !out; i++) {
		if (!l4h_foreign_events_collect_owned(mask, s->foreign_owner, &out) && out)
			break;
		out = 0;
		udelay(1);
	}
	return out;
}

static int fdrt_foreign_claim(struct fdrt_state *s, unsigned long mask, unsigned long owner)
{
	if (l4h_foreign_events_claim(mask, owner)) {
		pr_err("FDRT: FAIL foreign initial claim cpu=%d mask=%lx owner=%lx\n", s->cpu, mask, owner);
		return -EIO;
	}
	s->foreign_owner = owner;
	s->foreign_claimed = true;
	if (!l4h_foreign_events_claim(mask, FDRT_FOREIGN_WRONG_OWNER)) {
		pr_err("FDRT: FAIL foreign collision accepted cpu=%d mask=%lx\n", s->cpu, mask);
		return -EIO;
	}
	if (l4h_foreign_events_release(mask, owner) ||
	    l4h_foreign_events_claim(mask, FDRT_FOREIGN_WRONG_OWNER) ||
	    l4h_foreign_events_release(mask, FDRT_FOREIGN_WRONG_OWNER) ||
	    l4h_foreign_events_claim(mask, owner)) {
		pr_err("FDRT: FAIL foreign release/reclaim cpu=%d mask=%lx owner=%lx\n", s->cpu, mask, owner);
		return -EIO;
	}
	pr_info("FDRT: foreign claim/collision/release/reclaim PASS cpu=%d mask=%lx owner=%lx\n",
		s->cpu, mask, owner);
	return 0;
}

static int fdrt_foreign_release(struct fdrt_state *s, unsigned long mask)
{
	int err = 0;

	if (!s->foreign_claimed)
		return 0;
	if (l4h_foreign_events_release(mask, s->foreign_owner)) {
		pr_err("FDRT: FAIL foreign final release cpu=%d mask=%lx owner=%lx\n",
		       s->cpu, mask, s->foreign_owner);
		err = -EIO;
	}
	s->foreign_claimed = false;
	return err;
}

static unsigned long fdrt_foreign_owner_word_read(int cpu)
{
	struct l4h_event_page *evt = l4h_vcpus[cpu].evt;

	return evt ? READ_ONCE(evt->reserved[L4H_EVENT_FOREIGN_OWNERS]) : 0;
}

static unsigned int fdrt_foreign_owner_byte(int cpu, unsigned int index)
{
	return (fdrt_foreign_owner_word_read(cpu) >> (index * 8)) & 0xff;
}

static unsigned long fdrt_foreign_bits_present(int cpu, unsigned long mask)
{
	return (READ_ONCE(l4h_vcpus[cpu].ntfn_pending) |
		fdrt_foreign_pending_read(cpu)) & mask;
}

static void fdrt_foreign_clear_bits(int cpu, unsigned long mask)
{
	struct l4h_event_page *evt = l4h_vcpus[cpu].evt;

	__atomic_and_fetch(&l4h_vcpus[cpu].ntfn_pending, ~mask, __ATOMIC_ACQ_REL);
	if (evt)
		__atomic_and_fetch(&evt->reserved[L4H_EVENT_FOREIGN_PENDING], ~mask,
				   __ATOMIC_ACQ_REL);
}

static int fdrt_foreign_negative_tests(struct fdrt_state *s)
{
	int cpu = s->cpu, err = 0, ret;
	unsigned long out, legacy;

#define FDRT_NEG_CHECK(cond, fmt, ...) \
	do { \
		if (cond) { \
			pr_err("FDRT: FAIL " fmt "\n", ##__VA_ARGS__); \
			err = -EIO; \
			goto out; \
		} \
	} while (0)
#define FDRT_NEG_INVALID_OP(op, desc) \
	do { \
		unsigned long owners_before = fdrt_foreign_owner_word_read(cpu); \
		unsigned long bits_before = fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK); \
		ret = (op); \
		FDRT_NEG_CHECK(!ret, "foreign invalid %s accepted cpu=%d", desc, cpu); \
		FDRT_NEG_CHECK(fdrt_foreign_owner_word_read(cpu) != owners_before || \
			       fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK) != bits_before, \
			       "foreign invalid %s mutated state cpu=%d owners=%lx/%lx bits=%lx/%lx", \
			       desc, cpu, owners_before, fdrt_foreign_owner_word_read(cpu), \
			       bits_before, fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK)); \
	} while (0)
#define FDRT_NEG_INVALID_COLLECT(mask, owner, desc) \
	do { \
		unsigned long owners_before = fdrt_foreign_owner_word_read(cpu); \
		unsigned long bits_before = fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK); \
		out = 1; \
		ret = l4h_foreign_events_collect_owned(mask, owner, &out); \
		FDRT_NEG_CHECK(!ret, "foreign invalid %s accepted cpu=%d", desc, cpu); \
		FDRT_NEG_CHECK(out, "foreign invalid %s left output cpu=%d out=%lx", desc, cpu, out); \
		FDRT_NEG_CHECK(fdrt_foreign_owner_word_read(cpu) != owners_before || \
			       fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK) != bits_before, \
			       "foreign invalid %s consumed or mutated cpu=%d owners=%lx/%lx bits=%lx/%lx", \
			       desc, cpu, owners_before, fdrt_foreign_owner_word_read(cpu), \
			       bits_before, fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK)); \
	} while (0)
#define FDRT_NEG_LEGACY_INVALID(mask, desc) \
	do { \
		unsigned long owners_before = fdrt_foreign_owner_word_read(cpu); \
		unsigned long bits_before = fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK); \
		legacy = l4h_foreign_events_collect(mask); \
		FDRT_NEG_CHECK(legacy, "foreign invalid legacy %s observed cpu=%d legacy=%lx", \
			       desc, cpu, legacy); \
		FDRT_NEG_CHECK(fdrt_foreign_owner_word_read(cpu) != owners_before || \
			       fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK) != bits_before, \
			       "foreign invalid legacy %s consumed or mutated cpu=%d owners=%lx/%lx bits=%lx/%lx", \
			       desc, cpu, owners_before, fdrt_foreign_owner_word_read(cpu), \
			       bits_before, fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK)); \
	} while (0)

	/* These bits are unused by the probes.  The test owner values are
	 * cooperative harness identifiers, just like the probe owners. */
	if (fdrt_foreign_owner_byte(cpu, 3) || fdrt_foreign_owner_byte(cpu, 4) ||
	    fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK)) {
		pr_err("FDRT: FAIL foreign negative baseline dirty cpu=%d owners=%x/%x bits=%lx\n",
		       cpu, fdrt_foreign_owner_byte(cpu, 3), fdrt_foreign_owner_byte(cpu, 4),
		       fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK));
		return -EIO;
	}

	FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(0, FDRT_NEG_OWNER), "zero-mask claim");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_release(0, FDRT_NEG_OWNER), "zero-mask release");
	FDRT_NEG_INVALID_COLLECT(0, FDRT_NEG_OWNER, "zero-mask collect");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(1ull << 31, FDRT_NEG_OWNER), "low-out-of-range claim");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(1ull << 40, FDRT_NEG_OWNER), "high-out-of-range claim");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_release(1ull << 31, FDRT_NEG_OWNER), "low-out-of-range release");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_release(1ull << 40, FDRT_NEG_OWNER), "high-out-of-range release");
	FDRT_NEG_INVALID_COLLECT(1ull << 31, FDRT_NEG_OWNER, "low-out-of-range collect");
	FDRT_NEG_INVALID_COLLECT(1ull << 40, FDRT_NEG_OWNER, "high-out-of-range collect");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(FDRT_NEG_BIT0, 0), "owner-zero claim");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(FDRT_NEG_BIT0, 0x100), "owner-large claim");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_release(FDRT_NEG_BIT0, 0), "owner-zero release");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_release(FDRT_NEG_BIT0, 0x100), "owner-large release");
	FDRT_NEG_INVALID_COLLECT(FDRT_NEG_BIT0, 0, "owner-zero collect");
	FDRT_NEG_INVALID_COLLECT(FDRT_NEG_BIT0, 0x100, "owner-large collect");
	FDRT_NEG_LEGACY_INVALID(0, "zero-mask collect");
	FDRT_NEG_LEGACY_INVALID(1ull << 31, "low-out-of-range collect");
	FDRT_NEG_LEGACY_INVALID(1ull << 40, "high-out-of-range collect");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(FDRT_NEG_BIT0 | (1ull << 31), FDRT_NEG_OWNER),
			    "mixed-low claim");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_claim(FDRT_NEG_BIT0 | (1ull << 40), FDRT_NEG_OWNER),
			    "mixed-high claim");
	__atomic_or_fetch(&l4h_vcpus[cpu].ntfn_pending, FDRT_NEG_BIT0, __ATOMIC_RELEASE);
	FDRT_NEG_LEGACY_INVALID(FDRT_NEG_BIT0 | (1ull << 31), "mixed-low collect");
	FDRT_NEG_LEGACY_INVALID(FDRT_NEG_BIT0 | (1ull << 40), "mixed-high collect");
	legacy = l4h_foreign_events_collect(FDRT_NEG_BIT0);
	FDRT_NEG_CHECK(legacy != FDRT_NEG_BIT0 || fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0),
		       "foreign mixed legacy setup collect failed cpu=%d legacy=%lx bits=%lx",
		       cpu, legacy, fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0));
	FDRT_NEG_CHECK(l4h_foreign_events_claim(FDRT_NEG_BIT0, FDRT_NEG_OWNER),
		       "foreign mixed-release setup claim failed cpu=%d", cpu);
	FDRT_NEG_INVALID_OP(l4h_foreign_events_release(FDRT_NEG_BIT0 | (1ull << 31), FDRT_NEG_OWNER),
			    "mixed-low release");
	FDRT_NEG_INVALID_OP(l4h_foreign_events_release(FDRT_NEG_BIT0 | (1ull << 40), FDRT_NEG_OWNER),
			    "mixed-high release");
	__atomic_or_fetch(&l4h_vcpus[cpu].ntfn_pending, FDRT_NEG_BIT0, __ATOMIC_RELEASE);
	FDRT_NEG_INVALID_COLLECT(FDRT_NEG_BIT0 | (1ull << 31), FDRT_NEG_OWNER,
				 "mixed-low collect");
	FDRT_NEG_INVALID_COLLECT(FDRT_NEG_BIT0 | (1ull << 40), FDRT_NEG_OWNER,
				 "mixed-high collect");
	out = 0;
	FDRT_NEG_CHECK(l4h_foreign_events_collect_owned(FDRT_NEG_BIT0, FDRT_NEG_OWNER, &out) ||
		       out != FDRT_NEG_BIT0 || fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0),
		       "foreign mixed setup collect failed cpu=%d out=%lx bits=%lx",
		       cpu, out, fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0));
	FDRT_NEG_CHECK(l4h_foreign_events_release(FDRT_NEG_BIT0, FDRT_NEG_OWNER),
		       "foreign mixed setup release failed cpu=%d", cpu);
	pr_info("FDRT: foreign invalid input rejected cpu=%d\n", cpu);

	__atomic_or_fetch(&l4h_vcpus[cpu].ntfn_pending, FDRT_NEG_BIT0, __ATOMIC_RELEASE);
	legacy = l4h_foreign_events_collect(FDRT_NEG_BIT0);
	FDRT_NEG_CHECK(legacy != FDRT_NEG_BIT0,
		       "foreign unclaimed legacy collect cpu=%d legacy=%lx", cpu, legacy);
	FDRT_NEG_CHECK(fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0),
		       "foreign unclaimed legacy collect did not consume cpu=%d bits=%lx",
		       cpu, fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0));
	FDRT_NEG_CHECK(l4h_foreign_events_claim(FDRT_NEG_BIT0, FDRT_NEG_OWNER),
		       "foreign legacy-test claim failed cpu=%d", cpu);
	__atomic_or_fetch(&l4h_vcpus[cpu].ntfn_pending, FDRT_NEG_BIT0, __ATOMIC_RELEASE);
	legacy = l4h_foreign_events_collect(FDRT_NEG_BIT0);
	FDRT_NEG_CHECK(legacy,
		       "foreign claimed legacy collect observed cpu=%d legacy=%lx", cpu, legacy);
	FDRT_NEG_CHECK(fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0) != FDRT_NEG_BIT0,
		       "foreign claimed legacy collect consumed cpu=%d bits=%lx",
		       cpu, fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0));
	out = 1;
	ret = l4h_foreign_events_collect_owned(FDRT_NEG_BIT0, FDRT_NEG_OTHER, &out);
	FDRT_NEG_CHECK(!ret, "foreign wrong-owner collect accepted cpu=%d", cpu);
	FDRT_NEG_CHECK(out, "foreign wrong-owner collect left output cpu=%d out=%lx", cpu, out);
	FDRT_NEG_CHECK(fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0) != FDRT_NEG_BIT0,
		       "foreign wrong-owner collect consumed cpu=%d bits=%lx",
		       cpu, fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0));
	out = 0;
	FDRT_NEG_CHECK(l4h_foreign_events_collect_owned(FDRT_NEG_BIT0, FDRT_NEG_OWNER, &out) ||
		       out != FDRT_NEG_BIT0,
		       "foreign owner collect failed cpu=%d out=%lx", cpu, out);
	FDRT_NEG_CHECK(fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0),
		       "foreign owner collect did not consume cpu=%d bits=%lx",
		       cpu, fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0));
	FDRT_NEG_CHECK(l4h_foreign_events_release(FDRT_NEG_BIT0, FDRT_NEG_OWNER),
		       "foreign legacy-test release failed cpu=%d", cpu);
	pr_info("FDRT: foreign legacy unclaimed compatibility PASS cpu=%d\n", cpu);

	FDRT_NEG_CHECK(l4h_foreign_events_claim(FDRT_NEG_BIT1, FDRT_NEG_OTHER),
		       "foreign collision setup claim failed cpu=%d", cpu);
	ret = l4h_foreign_events_claim(FDRT_NEG_MASK, FDRT_NEG_OWNER);
	FDRT_NEG_CHECK(!ret, "foreign partial collision claim accepted cpu=%d", cpu);
	FDRT_NEG_CHECK(fdrt_foreign_owner_byte(cpu, 3),
		       "foreign partial collision mutated bit0 owner cpu=%d owner=%x",
		       cpu, fdrt_foreign_owner_byte(cpu, 3));
	FDRT_NEG_CHECK(fdrt_foreign_owner_byte(cpu, 4) != FDRT_NEG_OTHER,
		       "foreign partial collision mutated bit1 owner cpu=%d owner=%x",
		       cpu, fdrt_foreign_owner_byte(cpu, 4));
	FDRT_NEG_CHECK(l4h_foreign_events_release(FDRT_NEG_BIT1, FDRT_NEG_OTHER),
		       "foreign collision setup release failed cpu=%d", cpu);

	FDRT_NEG_CHECK(l4h_foreign_events_claim(FDRT_NEG_MASK, FDRT_NEG_OWNER),
		       "foreign multi-bit claim failed cpu=%d", cpu);
	ret = l4h_foreign_events_release(FDRT_NEG_MASK, FDRT_FOREIGN_WRONG_OWNER);
	FDRT_NEG_CHECK(!ret, "foreign wrong-owner multi-bit release accepted cpu=%d", cpu);
	FDRT_NEG_CHECK(fdrt_foreign_owner_byte(cpu, 3) != FDRT_NEG_OWNER,
		       "foreign wrong-owner release mutated bit0 cpu=%d owner=%x",
		       cpu, fdrt_foreign_owner_byte(cpu, 3));
	FDRT_NEG_CHECK(fdrt_foreign_owner_byte(cpu, 4) != FDRT_NEG_OWNER,
		       "foreign wrong-owner release mutated bit1 cpu=%d owner=%x",
		       cpu, fdrt_foreign_owner_byte(cpu, 4));
	__atomic_or_fetch(&l4h_vcpus[cpu].ntfn_pending, FDRT_NEG_MASK, __ATOMIC_RELEASE);
	out = 1;
	ret = l4h_foreign_events_collect_owned(FDRT_NEG_MASK, FDRT_FOREIGN_WRONG_OWNER, &out);
	FDRT_NEG_CHECK(!ret, "foreign wrong-owner multi-bit collect accepted cpu=%d", cpu);
	FDRT_NEG_CHECK(out, "foreign wrong-owner multi-bit collect left output cpu=%d out=%lx", cpu, out);
	FDRT_NEG_CHECK(fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK) != FDRT_NEG_MASK,
		       "foreign wrong-owner multi-bit collect consumed cpu=%d bits=%lx",
		       cpu, fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK));
	FDRT_NEG_CHECK(l4h_foreign_events_release(FDRT_NEG_BIT1, FDRT_NEG_OWNER),
		       "foreign partial setup release failed cpu=%d", cpu);
	FDRT_NEG_CHECK(l4h_foreign_events_claim(FDRT_NEG_BIT1, FDRT_NEG_OTHER),
		       "foreign partial setup claim failed cpu=%d", cpu);
	ret = l4h_foreign_events_release(FDRT_NEG_MASK, FDRT_NEG_OWNER);
	FDRT_NEG_CHECK(!ret, "foreign mixed-owner release owner accepted cpu=%d", cpu);
	FDRT_NEG_CHECK(fdrt_foreign_owner_byte(cpu, 3) != FDRT_NEG_OWNER ||
		       fdrt_foreign_owner_byte(cpu, 4) != FDRT_NEG_OTHER,
		       "foreign mixed-owner release mutated owners cpu=%d owners=%x/%x",
		       cpu, fdrt_foreign_owner_byte(cpu, 3), fdrt_foreign_owner_byte(cpu, 4));
	out = 1;
	ret = l4h_foreign_events_collect_owned(FDRT_NEG_MASK, FDRT_NEG_OWNER, &out);
	FDRT_NEG_CHECK(!ret, "foreign partial-owner collect accepted cpu=%d", cpu);
	FDRT_NEG_CHECK(out, "foreign partial-owner collect left output cpu=%d out=%lx", cpu, out);
	FDRT_NEG_CHECK(fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK) != FDRT_NEG_MASK,
		       "foreign partial-owner collect consumed cpu=%d bits=%lx",
		       cpu, fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK));
	out = 0;
	FDRT_NEG_CHECK(l4h_foreign_events_collect_owned(FDRT_NEG_BIT0, FDRT_NEG_OWNER, &out) ||
		       out != FDRT_NEG_BIT0,
		       "foreign multi-bit owner collect bit0 failed cpu=%d out=%lx", cpu, out);
	FDRT_NEG_CHECK(fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0),
		       "foreign multi-bit bit0 collect did not consume cpu=%d bits=%lx",
		       cpu, fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT0));
	out = 0;
	FDRT_NEG_CHECK(l4h_foreign_events_collect_owned(FDRT_NEG_BIT1, FDRT_NEG_OTHER, &out) ||
		       out != FDRT_NEG_BIT1,
		       "foreign multi-bit owner collect bit1 failed cpu=%d out=%lx", cpu, out);
	FDRT_NEG_CHECK(fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT1),
		       "foreign multi-bit bit1 collect did not consume cpu=%d bits=%lx",
		       cpu, fdrt_foreign_bits_present(cpu, FDRT_NEG_BIT1));
	FDRT_NEG_CHECK(l4h_foreign_events_release(FDRT_NEG_BIT0, FDRT_NEG_OWNER) ||
		       l4h_foreign_events_release(FDRT_NEG_BIT1, FDRT_NEG_OTHER),
		       "foreign multi-bit final release failed cpu=%d", cpu);
	pr_info("FDRT: foreign multi-bit all-or-none PASS cpu=%d\n", cpu);

out:
	fdrt_foreign_clear_bits(cpu, FDRT_NEG_MASK);
	l4h_foreign_events_release(FDRT_NEG_BIT0, FDRT_NEG_OWNER);
	l4h_foreign_events_release(FDRT_NEG_BIT1, FDRT_NEG_OWNER);
	l4h_foreign_events_release(FDRT_NEG_BIT0, FDRT_NEG_OTHER);
	l4h_foreign_events_release(FDRT_NEG_BIT1, FDRT_NEG_OTHER);
	if (!err && (fdrt_foreign_owner_byte(cpu, 3) || fdrt_foreign_owner_byte(cpu, 4) ||
		     fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK))) {
		pr_err("FDRT: FAIL foreign negative-test residue cpu=%d owners=%x/%x bits=%lx\n",
		       cpu, fdrt_foreign_owner_byte(cpu, 3), fdrt_foreign_owner_byte(cpu, 4),
		       fdrt_foreign_bits_present(cpu, FDRT_NEG_MASK));
		err = -EIO;
	}
#undef FDRT_NEG_LEGACY_INVALID
#undef FDRT_NEG_INVALID_COLLECT
#undef FDRT_NEG_INVALID_OP
#undef FDRT_NEG_CHECK
	return err;
}

static atomic_t fdrt_iso_claimed = ATOMIC_INIT(0);
static atomic_t fdrt_iso_released = ATOMIC_INIT(0);

static int fdrt_foreign_isolation_test(struct fdrt_state *s, int id)
{
	unsigned long owner = FDRT_ISO_OWNER(id);
	unsigned long deadline;
	int err = 0;

	if (l4h_foreign_events_claim(FDRT_ISO_FOREIGN_BADGE, owner)) {
		pr_err("FDRT: FAIL foreign same-bit isolation claim cpu=%d owner=%lx\n",
		       s->cpu, owner);
		return -EIO;
	}
	if (fdrt_foreign_owner_byte(s->cpu, 5) != owner) {
		pr_err("FDRT: FAIL foreign same-bit isolation owner cpu=%d owner=%x/%lx\n",
		       s->cpu, fdrt_foreign_owner_byte(s->cpu, 5), owner);
		err = -EIO;
		goto out;
	}
	atomic_inc(&fdrt_iso_claimed);
	deadline = jiffies + FDRT_MD_TIMEOUT;
	while (atomic_read(&fdrt_iso_claimed) < 2 && time_before(jiffies, deadline))
		msleep(1);
	if (atomic_read(&fdrt_iso_claimed) < 2) {
		pr_err("FDRT: FAIL foreign same-bit isolation rendezvous cpu=%d count=%d\n",
		       s->cpu, atomic_read(&fdrt_iso_claimed));
		err = -ETIMEDOUT;
		goto out;
	}
	if (fdrt_foreign_owner_byte(s->cpu, 5) != owner) {
		pr_err("FDRT: FAIL foreign same-bit isolation overlap cpu=%d owner=%x/%lx\n",
		       s->cpu, fdrt_foreign_owner_byte(s->cpu, 5), owner);
		err = -EIO;
		goto out;
	}
out:
	if (l4h_foreign_events_release(FDRT_ISO_FOREIGN_BADGE, owner) && !err)
		err = -EIO;
	if (!err) {
		atomic_inc(&fdrt_iso_released);
		pr_info("FDRT: foreign same-bit vCPU isolation PASS cpu=%d owner=%lx\n",
			s->cpu, owner);
	}
	return err;
}

static unsigned long long fdrt_rdtsc(void)
{
	unsigned int lo, hi;

	__asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
	return ((unsigned long long)hi << 32) | lo;
}

static void fdrt_restore_timer(struct fdrt_state *s)
{
	if (!s->timer_armed)
		return;
	l4h_timer_arm(s->timer_saved_deadline);
	s->timer_armed = false;
}

static int fdrt_write_initial_fpu(struct fdrt_state *s)
{
	unsigned short fcw = FDRT_X87_FCW_SUPERVISOR;
	unsigned int mxcsr = 0x1f80;
	unsigned long long xmm0 = FDRT_XMM0_LOW;
	unsigned long long xstate_bv = 3;

	if (!s->fpu || s->fpu_size != FDRT_FPU_XSAVE_SIZE) {
		pr_err("FDRT: FAIL unsupported pinned xsave size=%lu\n", s->fpu_size);
		return -EIO;
	}
	memset(s->fpu, 0, s->fpu_size);
	memcpy(s->fpu + FDRT_XSAVE_FCW, &fcw, sizeof(fcw));
	memcpy(s->fpu + FDRT_XSAVE_MXCSR, &mxcsr, sizeof(mxcsr));
	memcpy(s->fpu + FDRT_XSAVE_XMM0, &xmm0, sizeof(xmm0));
	memcpy(s->fpu + FDRT_XSAVE_XSTATE_BV, &xstate_bv, sizeof(xstate_bv));
	if (l4h_fpu_write(&s->u, s->fpu, s->fpu_size)) {
		pr_err("FDRT: FAIL initial FPU write\n");
		return -EIO;
	}
	return 0;
}

static int fdrt_check_abi_evidence(struct fdrt_state *s, unsigned long *gp)
{
	unsigned long long xmm1;
	unsigned short fcw;
	int err;

	if (READ_ONCE(s->shared_words[2]) != FDRT_XMM0_LOW ||
	    READ_ONCE(s->shared_words[3]) != FDRT_SUPERVISOR_FS ||
	    READ_ONCE(s->shared_words[4]) != FDRT_SUPERVISOR_GS ||
	    (READ_ONCE(s->shared_words[6]) & 0xffff) != FDRT_X87_FCW_SUPERVISOR) {
		pr_err("FDRT: FAIL user ABI observation xmm0=%llx fs=%lx gs=%lx fcw=%lx\n",
		       READ_ONCE(s->shared_words[2]), READ_ONCE(s->shared_words[3]),
		       READ_ONCE(s->shared_words[4]), READ_ONCE(s->shared_words[6]));
		return -EIO;
	}
	l4h_user_sync_seg(&s->u, gp);
	if (gp[FDRT_GP_FS_BASE] != FDRT_USER_FS ||
	    gp[FDRT_GP_GS_BASE] != FDRT_USER_GS) {
		pr_err("FDRT: FAIL fs/gs sync fs=%lx gs=%lx\n",
		       gp[FDRT_GP_FS_BASE], gp[FDRT_GP_GS_BASE]);
		return -EIO;
	}
	err = l4h_fpu_read(&s->u, s->fpu, s->fpu_size);
	if (err) {
		pr_err("FDRT: FAIL FPU read err=%d\n", err);
		return -EIO;
	}
	memcpy(&xmm1, s->fpu + FDRT_XSAVE_XMM1, sizeof(xmm1));
	memcpy(&fcw, s->fpu + FDRT_XSAVE_FCW, sizeof(fcw));
	if (xmm1 != FDRT_XMM1_LOW || fcw != FDRT_X87_FCW_USER) {
		pr_err("FDRT: FAIL user FPU state xmm1=%llx fcw=%x\n", xmm1, fcw);
		return -EIO;
	}
	pr_info("FDRT: fpu PASS\n");
	pr_info("FDRT: fsgs PASS\n");
	return 0;
}

static int fdrt_timer_event(struct fdrt_state *s, unsigned long *gp,
				    unsigned long spin_start, unsigned long spin_end,
				    unsigned long pending)
{
	if (s->u.state != L4H_UCTX_PREEMPTED ||
	    gp[L4H_GP_IP] < spin_start || gp[L4H_GP_IP] >= spin_end) {
		pr_err("FDRT: FAIL timer state/ip state=%d ip=%lx range=%lx-%lx pending=%lx\n",
		       s->u.state, gp[L4H_GP_IP], spin_start, spin_end, pending);
		return -EIO;
	}
	if (fdrt_rdtsc() < s->timer_deadline) {
		fdrt_clear_badges(s, L4H_BADGE_TIMER);
		pr_info("FDRT: stale timer retry now=%llx deadline=%llx\n",
			fdrt_rdtsc(), s->timer_deadline);
		return 0;
	}
	fdrt_clear_badges(s, L4H_BADGE_TIMER);
	fdrt_restore_timer(s);
	s->timer_seen = true;
	if (s->shared_flush_seen)
		WRITE_ONCE(s->shared_words[0], 1UL);
	pr_info("FDRT: timer PASS\n");
	return 1;
}

static int fdrt_run_loop(struct fdrt_state *s, struct fdrt_frame *zero,
			 struct fdrt_frame *shared,
			 unsigned long after_getpid, unsigned long abi_sync,
			 unsigned long spin_start, unsigned long spin_end,
			 unsigned long ud2_ip, unsigned long ud2_fault_ip)
{
	unsigned long gp[FDRT_GP_WORDS] = { 0 };
	int err, stage = 0;

	gp[L4H_GP_SP] = FDRT_USER_SP;
	gp[L4H_GP_IP] = FDRT_USER_VA;
	gp[L4H_GP_EFLAGS] = FDRT_USER_RFLAGS;
	gp[FDRT_GP_FS_BASE] = FDRT_SUPERVISOR_FS;
	gp[FDRT_GP_GS_BASE] = FDRT_SUPERVISOR_GS;
	l4h_user_mark_dirty(&s->u, 1);

	for (int iter = 0; iter < 1024; iter++) {
		if (fdrt_lease_run(s, gp))
			return -EIO;
		if (s->u.stop == L4H_STOP_INTERRUPT) {
			unsigned long pending = READ_ONCE(l4h_vcpus[s->cpu].ntfn_pending);
			bool timer_was_armed = s->timer_armed && !s->timer_seen;
			bool controlled_window = atomic_read(&s->signal_arm) || timer_was_armed;

			if (!controlled_window) {
				/* Before arming, and after the controlled timer has been
				 * attributed, normal Linux events belong to the generic vCPU path. */
				l4h_poll_events();
				continue;
			}
			if ((pending | fdrt_foreign_pending_read(s->cpu)) & FDRT_SD_FOREIGN_BADGE) {
				unsigned long foreign, probe_pending;

				if (!s->foreign_poll_tested) {
					if (!(pending & FDRT_SD_FOREIGN_BADGE)) {
						pr_err("FDRT: FAIL foreign poll bypassed ntfn pending cpu=%d pending=%lx foreignq=%lx\n",
						       s->cpu, pending, fdrt_foreign_pending_read(s->cpu));
						return -EIO;
					}
					if (!l4h_vcpus[s->cpu].irqs_enabled || l4h_vcpus[s->cpu].in_irq) {
						pr_err("FDRT: FAIL foreign poll not generic-capable cpu=%d irqs=%d in_irq=%d\n",
						       s->cpu, l4h_vcpus[s->cpu].irqs_enabled, l4h_vcpus[s->cpu].in_irq);
						return -EIO;
					}
					l4h_poll_events();
					if ((READ_ONCE(l4h_vcpus[s->cpu].ntfn_pending) & FDRT_SD_FOREIGN_BADGE) ||
					    !(fdrt_foreign_pending_read(s->cpu) & FDRT_SD_FOREIGN_BADGE)) {
						pr_err("FDRT: FAIL foreign bit not moved cpu=%d pending=%lx foreignq=%lx\n",
						       s->cpu, READ_ONCE(l4h_vcpus[s->cpu].ntfn_pending),
						       fdrt_foreign_pending_read(s->cpu));
						return -EIO;
					}
					foreign = fdrt_foreign_events_collect(s, FDRT_SD_FOREIGN_BADGE);
					if (!(foreign & FDRT_SD_FOREIGN_BADGE)) {
						pr_err("FDRT: FAIL foreign bit lost across generic poll pending=%lx foreignq=%lx\n",
						       READ_ONCE(l4h_vcpus[s->cpu].ntfn_pending),
						       fdrt_foreign_pending_read(s->cpu));
						return -EIO;
					}
					s->foreign_poll_tested = true;
					pr_info("FDRT: foreign bit preserved across generic poll cpu=%d foreign=%lx\n",
						s->cpu, foreign);
				} else {
					foreign = fdrt_foreign_events_collect(s, FDRT_SD_FOREIGN_BADGE);
					if (!(foreign & FDRT_SD_FOREIGN_BADGE)) {
						pr_err("FDRT: FAIL foreign bit collect pending=%lx foreignq=%lx\n",
						       pending, fdrt_foreign_pending_read(s->cpu));
						return -EIO;
					}
				}
				probe_pending = pending | foreign;
				if (!s->preempt_seen) {
					if (!atomic_read(&s->signal_sent) ||
					    s->signal_cpu == s->cpu || s->signal_cpu < 0 ||
					    s->u.state != L4H_UCTX_PREEMPTED) {
						pr_err("FDRT: FAIL foreign probe state=%d pending=%lx sent=%d cpu=%d/%d\n",
						       s->u.state, probe_pending, atomic_read(&s->signal_sent),
						       s->signal_cpu, s->cpu);
						return -EIO;
					}
					if (gp[L4H_GP_IP] < spin_start || gp[L4H_GP_IP] >= spin_end) {
						pr_err("FDRT: FAIL preempt ip outside spin ip=%lx spin=%lx-%lx\n",
						       gp[L4H_GP_IP], spin_start, spin_end);
						return -EIO;
					}
					s->preempt_seen = true;
					if (fdrt_lease_protect_frame(s, &s->lease.h, shared,
								     FDRT_SHARED_VA, L4H_PROT_READ))
						return -EIO;
					s->shared_flush_test = true;
					s->timer_saved_deadline = l4h_vcpus[s->cpu].timer_deadline;
					fdrt_clear_badges(s, L4H_BADGE_TIMER);
					s->timer_deadline = fdrt_rdtsc() + FDRT_TIMER_DELTA;
					l4h_timer_arm(s->timer_deadline);
					s->timer_armed = true;
					pr_info("FDRT: cross-vcpu preempt PASS\n");
					pr_info("FDRT: sd foreign probe observed cpu=%d pending=%lx foreign=%lx\n",
						s->cpu, probe_pending, foreign);
					if ((probe_pending & L4H_BADGE_IPI) && READ_ONCE(l4h_vcpus[s->cpu].ipi_pending))
						pr_info("FDRT: sd foreign bit distinguished from Linux IPI cpu=%d pending=%lx\n",
							s->cpu, probe_pending);
				}
				atomic_set(&s->signal_arm, 0);
			}
			if ((pending & L4H_BADGE_TIMER) && timer_was_armed) {
				err = fdrt_timer_event(s, gp, spin_start, spin_end, pending);
				if (err < 0)
					return err;
				if (err > 0)
					l4h_poll_events();
				continue;
			}
			/* While the attributed probe or controlled timer is active, do not
			 * use the generic event path: foreign bits are moved out of
			 * line and Linux IPIs may remain pending without being probe
			 * probe evidence. */
			if ((pending & L4H_BADGE_IPI) && READ_ONCE(l4h_vcpus[s->cpu].ipi_pending))
				pr_info("FDRT: sd linux IPI deferred cpu=%d pending=%lx reasons=%lx\n",
					s->cpu, pending, READ_ONCE(l4h_vcpus[s->cpu].ipi_pending));
			if (!timer_was_armed)
				fdrt_clear_badges(s, L4H_BADGE_TIMER);
			continue;
		}
		if (s->shared_flush_test) {
			if (s->u.stop != L4H_STOP_PAGEFAULT ||
			    s->u.fault_addr != FDRT_SHARED_VA + 64 ||
			    (s->u.fault_code & 0x13) != 0x3) {
				pr_err("FDRT: FAIL shared write-flush fault stop=%d addr=%lx code=%lx\n",
				       s->u.stop, s->u.fault_addr, s->u.fault_code);
				return -EIO;
			}
			err = fdrt_lease_protect_frame(s, &s->lease.h, shared, FDRT_SHARED_VA,
						       L4H_PROT_READ | L4H_PROT_WRITE);
			if (err)
				return err;
			s->shared_flush_test = false;
			s->shared_flush_seen = true;
			if (s->timer_seen)
				WRITE_ONCE(s->shared_words[0], 1UL);
			pr_info("FDRT: lease write-flush PASS\n");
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
			err = fdrt_write_initial_fpu(s);
			if (err)
				return err;
			gp[L4H_GP_AX] = FDRT_GETPID_RESULT;
			l4h_user_mark_dirty(&s->u, 0);
			l4h_poll_events();
			atomic_set(&s->signal_arm, 1);
			stage = 1;
			break;
		case 1:
			if (s->u.stop == L4H_STOP_SYSCALL && gp[L4H_GP_AX] == FDRT_SYS_NOFSGS) {
				pr_err("FDRT: FAIL FSGSBASE unavailable in harness CPU\n");
				return -ENODEV;
			}
			err = fdrt_expect_syscall(s, gp, FDRT_SYS_GETPID, ULONG_MAX,
						  abi_sync, "ABI sync syscall");
			if (err)
				return err;
			err = fdrt_check_abi_evidence(s, gp);
			if (err)
				return err;
			gp[L4H_GP_AX] = 0;
			l4h_user_mark_dirty(&s->u, 0);
			stage = 2;
			break;
		case 2:
			if (!s->shared_flush_seen) {
				pr_err("FDRT: FAIL missing writable translation invalidation fault\n");
				return -EIO;
			}
			if (s->u.stop != L4H_STOP_PAGEFAULT ||
			    s->u.fault_addr != FDRT_FAULT_VA) {
				pr_err("FDRT: FAIL page fault stop=%d addr=%lx ip=%lx code=%lx\n",
				       s->u.stop, s->u.fault_addr, s->u.fault_ip,
				       s->u.fault_code);
				return -EIO;
			}
			if ((s->u.fault_code & 0x13) != 0x3) {
				pr_err("FDRT: FAIL write-protection fault code=%lx\n", s->u.fault_code);
				return -EIO;
			}
			err = fdrt_lease_protect_frame(s, &s->lease.h, zero, FDRT_FAULT_VA,
						       L4H_PROT_READ | L4H_PROT_WRITE);
			if (err)
				return err;
			stage = 3;
			break;
		case 3:
			if (!s->preempt_seen) {
				pr_err("FDRT: FAIL missing cross-vcpu preempt\n");
				return -EIO;
			}
			if (!s->timer_seen) {
				pr_err("FDRT: FAIL missing one-shot timer\n");
				return -EIO;
			}
			err = fdrt_expect_syscall(s, gp, FDRT_SYS_EXIT, FDRT_GETPID_RESULT,
						  0, "post-fault exit");
			if (err)
				return err;
			pr_info("FDRT: syscall/fault/resume PASS\n");
			gp[L4H_GP_IP] = ud2_ip;
			l4h_user_mark_dirty(&s->u, 0);
			stage = 4;
			break;
		case 4:
			if (s->u.stop != L4H_STOP_EXCEPTION || s->u.exc_number != 6 ||
			    s->u.fault_ip != ud2_fault_ip) {
				pr_err("FDRT: FAIL user exception stop=%d exc=%lx ip=%lx expected=%lx\n",
				       s->u.stop, s->u.exc_number, s->u.fault_ip, ud2_fault_ip);
				return -EIO;
			}
			l4h_user_sync_regs(&s->u, gp);
			if (gp[L4H_GP_IP] != ud2_fault_ip || gp[L4H_GP_AX] != FDRT_UD2_AX ||
			    gp[L4H_GP_DI] != FDRT_UD2_DI) {
				pr_err("FDRT: FAIL exception registers ip=%lx ax=%lx di=%lx\n",
				       gp[L4H_GP_IP], gp[L4H_GP_AX], gp[L4H_GP_DI]);
				return -EIO;
			}
			pr_info("FDRT: user exception PASS\n");
			return 0;
		}
	}
	pr_err("FDRT: FAIL event loop did not reach exception stage=%d\n", stage);
	return -EIO;
}

static int fdrt_prepare_context(struct fdrt_state *s, int cpu, bool deschedule_current)
{
	unsigned long flags_endpoint;
	int err;

	s->cpu = cpu;
	if (deschedule_current && l4h_vcpus[s->cpu].sc_owner)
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


enum fdrt_md_inject {
	FDRT_MD_INJECT_NONE,
	FDRT_MD_INJECT_AFTER_VSPACE,
	FDRT_MD_INJECT_AFTER_MAPPINGS,
	FDRT_MD_INJECT_AFTER_OBJECTS,
	FDRT_MD_INJECT_AFTER_CONFIGURE,
};

enum fdrt_md_run_mode {
	FDRT_MD_RUN_PREEMPT,
	FDRT_MD_RUN_EXIT,
	FDRT_MD_RUN_FAULT,
};

struct fdrt_md_domain {
	int id;
	int cpu;
	unsigned long magic;
	struct fdrt_state *s;
	struct fdrt_frame prog;
	struct fdrt_frame shared;
	unsigned long gp[FDRT_GP_WORDS];
	unsigned long spin_loop_start;
	unsigned long spin_loop_end;
	struct task_struct *runner;
	struct task_struct *signaler;
	struct completion run_done;
	struct completion sig_done;
	struct completion cleanup_done;
	atomic_t signal_arm;
	atomic_t signal_sent;
	atomic_t noise_arm;
	struct completion noise_done;
	struct completion callback_done;
	atomic_t callback_armed;
	unsigned long callback_complete_seq;
	unsigned long cancel_request_seq;
	unsigned long cleanup_after_callback_seq;
	int noise_sent;
	int signal_cpu;
	int sig_result;
	int cleanup_result;
	int run_mode;
	int run_result;
	unsigned long preempts;
};

static int fdrt_md_setup(struct fdrt_md_domain *d, enum fdrt_md_inject inject)
{
	struct fdrt_state *s;
	int err;

	memset(d->gp, 0, sizeof(d->gp));
	d->preempts = 0;
	atomic_set(&d->signal_arm, 0);
	atomic_set(&d->signal_sent, 0);
	atomic_set(&d->noise_arm, 0);
	d->noise_sent = 0;
	atomic_set(&d->callback_armed, 0);
	reinit_completion(&d->callback_done);
	d->callback_complete_seq = 0;
	d->cancel_request_seq = 0;
	d->cleanup_after_callback_seq = 0;
	d->signal_cpu = -1;
	d->sig_result = 0;
	d->run_result = 0;
	s = kzalloc(sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	d->s = s;
	s->u.fault_ep_vcpu = -1;
	s->u.sc_vcpu = -1;
	s->signal_cpu = -1;
	if (fdrt_lease_create(s, FDRT_LEASE_QUOTA_SINGLE))
		return -ENOMEM;
	if (inject == FDRT_MD_INJECT_AFTER_VSPACE)
		return FDRT_ERR_INJECTED;

	err = fdrt_frame_get(&d->prog);
	if (!err)
		err = fdrt_frame_get(&d->shared);
	if (err)
		return err;
	memcpy(d->prog.kva, fdrt_user_prog, fdrt_user_end - fdrt_user_prog);
	err = fdrt_lease_map_frame(s, &s->lease.h, &d->prog, FDRT_USER_VA, L4H_PROT_READ | L4H_PROT_EXEC);
	if (!err)
		err = fdrt_lease_map_frame(s, &s->lease.h, &d->shared, FDRT_SHARED_VA,
				     L4H_PROT_READ | L4H_PROT_WRITE);
	if (err)
		return err;
	if (inject == FDRT_MD_INJECT_AFTER_MAPPINGS)
		return FDRT_ERR_INJECTED;

	err = fdrt_prepare_context(s, d->cpu, false);
	if (err)
		return err;
	s->foreign_signal = fdrt_slot(s);
	if (!s->foreign_signal)
		return -ENOMEM;
	err = l4h_cnode_mint(s->foreign_signal, 64,
				     L4H_SLOT_VCPU(d->cpu) + L4H_VCPU_NTFN, L4H_ROOT_DEPTH,
				     L4H_RIGHT_WRITE, FDRT_MD_FOREIGN_BADGE(d->id));
	if (err)
		return -EIO;
	s->slot_filled[s->nr_slots - 1] = true;
	if (inject == FDRT_MD_INJECT_AFTER_OBJECTS)
		return FDRT_ERR_INJECTED;
	if (l4h_tcb_configure_user(s->u.tcb, l4h_empty_cnode_cptr(), s->vspace))
		return -EIO;

	s->shared_words = d->shared.kva;
	WRITE_ONCE(s->shared_words[10], d->magic);
	s->u.vspace = s->vspace;
	s->u.state = L4H_UCTX_FRESH;
	s->u.regs_valid = 1;
	d->gp[L4H_GP_SP] = FDRT_USER_SP;
	d->gp[L4H_GP_IP] = FDRT_USER_VA + (fdrt_user_spin_only - fdrt_user_prog);
	d->gp[L4H_GP_EFLAGS] = FDRT_USER_RFLAGS;
	d->spin_loop_start = FDRT_USER_VA + (fdrt_user_spin_only_loop - fdrt_user_prog);
	d->spin_loop_end = FDRT_USER_VA + (fdrt_user_spin_only_end - fdrt_user_prog);
	if (inject == FDRT_MD_INJECT_AFTER_CONFIGURE)
		return FDRT_ERR_INJECTED;
	return 0;
}

static void fdrt_md_noise_fn(void *data)
{
	struct fdrt_md_domain *d = data;

	complete(&d->noise_done);
}

static void fdrt_md_noise_barrier_fn(void *data)
{
	(void)data;
}

/* smp_call_function_single(..., wait=0) drops its CSD lock before the
 * asynchronous callback returns.  Completion of the callback is therefore
 * necessary but not sufficient: the module text must also be unreachable
 * before domain memory is released.  After joining the runner, wait for the
 * callback completion and then finish a second synchronous empty call on the
 * same target.  That second call cannot execute until the earlier callback
 * has fully returned on that vCPU.  If completion never happens, keep the
 * domain memory alive and fail closed instead of reusing it. */
static int fdrt_md_noise_drain(struct fdrt_md_domain *d)
{
	int err = 0;

	if (!atomic_read(&d->noise_arm))
		return 0;
	if (!wait_for_completion_timeout(&d->noise_done, FDRT_MD_TIMEOUT)) {
		pr_err("FDRT: FAIL md Linux IPI callback completion timeout cpu=%d\n", d->cpu);
		wait_for_completion(&d->noise_done);
		err = -ETIMEDOUT;
	}
	if (smp_call_function_single(d->cpu, fdrt_md_noise_barrier_fn, NULL, 1) && !err)
		err = -EIO;
	return err;
}

static void fdrt_kthread_wait_stop(void)
{
	while (!kthread_should_stop())
		msleep(1);
}

static int fdrt_md_runner(void *data)
{
	struct fdrt_md_domain *d = data;
	struct fdrt_state *s = d->s;
	int err = -EIO;

	d->run_result = -EIO;
	if (!s || l4h_this_vcpu_id() != d->cpu) {
		pr_err("FDRT: FAIL md runner cpu mismatch cpu=%d target=%d\n",
		       s ? l4h_this_vcpu_id() : -1, d->cpu);
		complete(&d->run_done);
		fdrt_kthread_wait_stop();
		return 0;
	}

	if (fdrt_foreign_claim(s, FDRT_MD_FOREIGN_BADGE(d->id), FDRT_MD_FOREIGN_OWNER(d->id)))
		goto out;
	if (s->foreign_isolation_test && fdrt_foreign_isolation_test(s, d->id))
		goto out;
	if (!s->lease.context_present && fdrt_lease_enter(s, &s->lease.h, &s->u))
		goto out;

	for (int iter = 0; iter < 256; iter++) {
		unsigned long pending = READ_ONCE(l4h_vcpus[d->cpu].ntfn_pending);

		if (!(atomic_read(&d->signal_arm) &&
		      ((pending | fdrt_foreign_pending_read(d->cpu)) & FDRT_MD_FOREIGN_BADGE(d->id)))) {
			if (fdrt_lease_run(s, d->gp))
				goto out;
			if (s->u.stop != L4H_STOP_INTERRUPT) {
				if (d->run_mode == FDRT_MD_RUN_FAULT &&
				    s->u.stop == L4H_STOP_EXCEPTION && s->u.exc_number == 6) {
					if (!d->preempts) {
						pr_err("FDRT: FAIL md fault without prior preempt\n");
						goto out;
					}
					err = 0;
					goto out;
				}
				if (s->u.stop == L4H_STOP_SYSCALL && d->gp[L4H_GP_AX] == FDRT_SYS_EXIT &&
				    d->gp[L4H_GP_DI] == d->magic) {
					if (d->run_mode == FDRT_MD_RUN_PREEMPT) {
						pr_err("FDRT: FAIL md exit before preempt\n");
						goto out;
					}
					err = 0;
					goto out;
				}
				pr_err("FDRT: FAIL md unexpected stop=%d ax=%lx di=%lx ip=%lx\n",
				       s->u.stop, d->gp[L4H_GP_AX], d->gp[L4H_GP_DI], d->gp[L4H_GP_IP]);
				goto out;
			}
			pending = READ_ONCE(l4h_vcpus[d->cpu].ntfn_pending);
		}

		if (!atomic_read(&d->signal_arm)) {
			/* Before arming there can be no probe signal, so generic event
			 * collection cannot consume probe evidence. Once the user is
			 * demonstrably spinning, drain the shared vCPU event path one
			 * last time and arm the one-shot cross-vCPU signal. */
			l4h_poll_events();
			if (!d->preempts && READ_ONCE(s->shared_words[1]) && READ_ONCE(s->shared_words[8])) {
				l4h_poll_events();
				atomic_set(&d->signal_arm, 1);
			}
			continue;
		}
		if (!((pending | fdrt_foreign_pending_read(d->cpu)) & FDRT_MD_FOREIGN_BADGE(d->id))) {
			/* Linux IPIs may be pending in this short controlled window.
			 * They are not probe evidence and are delivered after the
			 * attributed foreign bit is consumed. Do not call the generic
			 * event path here: it would drain foreign bits without routing. */
			if ((pending & L4H_BADGE_IPI) && READ_ONCE(l4h_vcpus[d->cpu].ipi_pending))
				pr_info("FDRT: md linux IPI deferred cpu=%d pending=%lx reasons=%lx\n",
					d->cpu, pending, READ_ONCE(l4h_vcpus[d->cpu].ipi_pending));
			if (pending & L4H_BADGE_TIMER)
				fdrt_clear_badges(s, L4H_BADGE_TIMER);
			continue;
		}
		if (d->signal_cpu == d->cpu || d->signal_cpu < 0 ||
		    s->u.state != L4H_UCTX_PREEMPTED) {
			pr_err("FDRT: FAIL md foreign probe state state=%d pending=%lx foreign=%llx cpu=%d/%d\n",
			       s->u.state, pending, FDRT_MD_FOREIGN_BADGE(d->id),
			       d->signal_cpu, d->cpu);
			goto out;
		}
		if (d->gp[L4H_GP_IP] < d->spin_loop_start ||
		    d->gp[L4H_GP_IP] >= d->spin_loop_end) {
			pr_err("FDRT: FAIL md preempt ip=%lx range=%lx-%lx\n",
			       d->gp[L4H_GP_IP], d->spin_loop_start, d->spin_loop_end);
			goto out;
		}
		{
			unsigned long foreign = fdrt_foreign_events_collect(s, FDRT_MD_FOREIGN_BADGE(d->id));
			unsigned long probe_pending = pending | foreign;

			if (!(foreign & FDRT_MD_FOREIGN_BADGE(d->id))) {
				pr_err("FDRT: FAIL md foreign bit collect cpu=%d pending=%lx foreignq=%lx\n",
				       d->cpu, pending, fdrt_foreign_pending_read(d->cpu));
				goto out;
			}
			pr_info("FDRT: md foreign probe observed cpu=%d pending=%lx foreign=%lx\n",
				d->cpu, probe_pending, foreign);
			if ((probe_pending & L4H_BADGE_IPI) && READ_ONCE(l4h_vcpus[d->cpu].ipi_pending))
				pr_info("FDRT: md foreign bit distinguished from Linux IPI cpu=%d pending=%lx\n",
					d->cpu, probe_pending);
		}
		d->preempts++;
		atomic_set(&d->signal_arm, 0);
		l4h_poll_events();
		if (d->run_mode == FDRT_MD_RUN_PREEMPT) {
			err = 0;
			goto out;
		}
	}
	pr_err("FDRT: FAIL md event loop exhausted sent=%d cpu=%d/%d rendezvous=%lx heartbeat=%lx ipi=%lx ntfn=%lx state=%d stop=%d\n",
	       atomic_read(&d->signal_sent), d->signal_cpu, d->cpu,
	       READ_ONCE(s->shared_words[1]), READ_ONCE(s->shared_words[8]),
	       READ_ONCE(l4h_vcpus[d->cpu].ipi_pending), READ_ONCE(l4h_vcpus[d->cpu].ntfn_pending),
	       s->u.state, s->u.stop);
out:
	{
		int release_err = fdrt_foreign_release(s, FDRT_MD_FOREIGN_BADGE(d->id));

		if (release_err && !err)
			err = release_err;
	}
	d->run_result = err;
	complete(&d->run_done);
	fdrt_kthread_wait_stop();
	return 0;
}

static int fdrt_md_signaler(void *data)
{
	struct fdrt_md_domain *d = data;
	struct fdrt_state *s = d->s;
	unsigned long deadline = jiffies + FDRT_MD_TIMEOUT;

	d->sig_result = -ETIMEDOUT;
	while (time_before(jiffies, deadline)) {
		if (s && atomic_read(&d->signal_arm)) {
			if (!d->noise_sent) {
				d->noise_sent = 1;
				if (!smp_call_function_single(d->cpu, fdrt_md_noise_fn, d, 0))
					atomic_set(&d->noise_arm, 1);
			}
			d->signal_cpu = l4h_this_vcpu_id();
			if (!atomic_xchg(&d->signal_sent, 1))
				pr_info("FDRT: md foreign probe signal sent cpu=%d target=%d badge=%llx\n",
					d->signal_cpu, d->cpu, FDRT_MD_FOREIGN_BADGE(d->id));
			/* The experimental provider overlay preserves foreign bits across
			 * generic collection, so the controlled probe is one-shot. */
			l4h_signal(s->foreign_signal);
			d->sig_result = 0;
			break;
		}
		msleep(1);
	}
	if (d->sig_result)
		pr_err("FDRT: FAIL md signaler timeout cpu=%d target=%d rendezvous=%lx heartbeat=%lx ipi=%lx\n",
		       l4h_this_vcpu_id(), d->cpu,
		       s ? READ_ONCE(s->shared_words[1]) : 0,
		       s ? READ_ONCE(s->shared_words[8]) : 0,
		       READ_ONCE(l4h_vcpus[d->cpu].ipi_pending));
	complete(&d->sig_done);
	fdrt_kthread_wait_stop();
	return 0;
}

static int fdrt_md_start_runner(struct fdrt_md_domain *d, enum fdrt_md_run_mode mode)
{
	reinit_completion(&d->run_done);
	d->run_mode = mode;
	d->run_result = -EIO;
	d->runner = kthread_create(fdrt_md_runner, d, "fdrt_md_run%d", d->id);
	if (IS_ERR(d->runner)) {
		d->runner = NULL;
		return PTR_ERR(d->runner);
	}
	kthread_bind(d->runner, d->cpu);
	wake_up_process(d->runner);
	return 0;
}

static int fdrt_md_start_signaler(struct fdrt_md_domain *d, int origin_cpu)
{
	reinit_completion(&d->sig_done);
	atomic_set(&d->signal_sent, 0);
	atomic_set(&d->noise_arm, 0);
	d->noise_sent = 0;
	d->signal_cpu = -1;
	d->sig_result = -EIO;
	d->signaler = kthread_create(fdrt_md_signaler, d, "fdrt_md_sig%d", d->id);
	if (IS_ERR(d->signaler)) {
		d->signaler = NULL;
		return PTR_ERR(d->signaler);
	}
	kthread_bind(d->signaler, origin_cpu);
	wake_up_process(d->signaler);
	return 0;
}

static int fdrt_md_wait_runner(struct fdrt_md_domain *d)
{
	int err;

	if (!d->runner)
		return -ENODEV;
	if (!wait_for_completion_timeout(&d->run_done, FDRT_MD_TIMEOUT)) {
		if (d->s) {
			WRITE_ONCE(d->s->shared_words[0], 1UL);
			l4h_signal(L4H_CPTR(L4H_SLOT_VCPU(d->cpu) + L4H_VCPU_IPI));
		}
		wait_for_completion_timeout(&d->run_done, msecs_to_jiffies(500));
		d->run_result = -ETIMEDOUT;
	}
	err = d->run_result;
	if (d->runner) {
		kthread_stop(d->runner);
		d->runner = NULL;
	}
	return err;
}

static int fdrt_md_wait_signaler(struct fdrt_md_domain *d)
{
	int err;

	if (!d->signaler)
		return -ENODEV;
	if (!wait_for_completion_timeout(&d->sig_done, FDRT_MD_TIMEOUT))
		d->sig_result = -ETIMEDOUT;
	err = d->sig_result;
	if (d->signaler) {
		kthread_stop(d->signaler);
		d->signaler = NULL;
	}
	return err;
}

static int fdrt_md_preempt_once(struct fdrt_md_domain *d, int origin_cpu)
{
	int err, sigerr, drain_err;

	err = fdrt_md_start_runner(d, FDRT_MD_RUN_PREEMPT);
	if (!err)
		err = fdrt_md_start_signaler(d, origin_cpu);
	if (!err) {
		sigerr = fdrt_md_wait_signaler(d);
		err = fdrt_md_wait_runner(d);
		if (!err)
			err = sigerr;
	} else {
		if (d->signaler)
			fdrt_md_wait_signaler(d);
		if (d->runner)
			fdrt_md_wait_runner(d);
	}
	drain_err = fdrt_md_noise_drain(d);
	if (!err)
		err = drain_err;
	return err;
}

static int fdrt_md_run_to_exit(struct fdrt_md_domain *d)
{
	/* The controlled signal phase is over: later reasonless kicks are normal
	 * shared-vCPU events, not probe evidence. */
	atomic_set(&d->signal_arm, 0);
	atomic_set(&d->signal_sent, 0);
	atomic_set(&d->noise_arm, 0);
	d->noise_sent = 0;
	d->signal_cpu = -1;
	int err = fdrt_md_start_runner(d, FDRT_MD_RUN_EXIT);

	if (!err)
		err = fdrt_md_wait_runner(d);
	return err;
}

static int fdrt_md_cleanup_thread(void *data)
{
	struct fdrt_md_domain *d = data;
	struct fdrt_state *s = d->s;
	int destroy_err = 0;

	if (atomic_read(&d->callback_armed)) {
		if (!wait_for_completion_timeout(&d->callback_done, FDRT_MD_TIMEOUT)) {
			pr_err("FDRT: FAIL md hostcall callback completion timeout domain=%d\n", d->id);
			wait_for_completion(&d->callback_done);
			destroy_err = -ETIMEDOUT;
		}
		d->cleanup_after_callback_seq = atomic_inc_return(&fdrt_md_order_next);
	}
	if (s && s->lease.h.lease_id && !s->lease.released) {
		int lease_err = fdrt_lease_destroy(s, &s->lease.h, s->lease.h.revoke_token);

		if (lease_err && !destroy_err)
			destroy_err = lease_err;
	}
	if (destroy_err)
		pr_err("FDRT: FAIL md lease destroy domain=%d err=%d\n", d->id, destroy_err);
	d->cleanup_result = destroy_err;
	fdrt_frame_put(&d->shared);
	fdrt_frame_put(&d->prog);
	if (s) {
		fdrt_cleanup(s);
		kfree(s);
		d->s = NULL;
	}
	complete(&d->cleanup_done);
	fdrt_kthread_wait_stop();
	return 0;
}

static int fdrt_md_cleanup(struct fdrt_md_domain *d)
{
	struct task_struct *t;
	int err;

	if (!d->s)
		return 0;
	d->cleanup_result = -EIO;
	reinit_completion(&d->cleanup_done);
	t = kthread_create(fdrt_md_cleanup_thread, d, "fdrt_md_clean%d", d->id);
	if (IS_ERR(t)) {
		pr_err("FDRT: FAIL md cleanup thread err=%ld\n", PTR_ERR(t));
		return PTR_ERR(t);
	}
	kthread_bind(t, d->cpu);
	wake_up_process(t);
	if (!wait_for_completion_timeout(&d->cleanup_done, FDRT_MD_TIMEOUT))
		err = -ETIMEDOUT;
	else
		err = d->cleanup_result;
	kthread_stop(t);
	return err;
}

static int fdrt_md_cleanup_pair(struct fdrt_md_domain *a, struct fdrt_md_domain *b)
{
	int err = fdrt_md_cleanup(a);
	int err2 = fdrt_md_cleanup(b);

	return err ?: err2;
}

static int fdrt_md_wait_spinning(struct fdrt_md_domain *d)
{
	unsigned long deadline = jiffies + FDRT_MD_TIMEOUT;

	while (time_before(jiffies, deadline)) {
		if (d->s && READ_ONCE(d->s->shared_words[1]) &&
		    READ_ONCE(d->s->shared_words[8]))
			return 0;
		msleep(1);
	}
	return -ETIMEDOUT;
}

static int fdrt_md_concurrency_evidence(struct fdrt_md_domain *a,
					struct fdrt_md_domain *b)
{
	unsigned int overlapping = 0;

	for (int sample = 0; sample < 8; sample++) {
		unsigned long a0 = READ_ONCE(a->s->shared_words[8]);
		unsigned long b0 = READ_ONCE(b->s->shared_words[8]);
		unsigned long a1, b1;

		udelay(1000);
		a1 = READ_ONCE(a->s->shared_words[8]);
		b1 = READ_ONCE(b->s->shared_words[8]);
		if (a1 != a0 && b1 != b0)
			overlapping++;
	}
	if (overlapping < 4) {
		pr_err("FDRT: FAIL md heartbeat overlap windows=%u\n", overlapping);
		return -EIO;
	}
	return 0;
}

static int fdrt_md_wait_preempts(struct fdrt_md_domain *d, unsigned long count)
{
	unsigned long deadline = jiffies + FDRT_MD_TIMEOUT;

	while (time_before(jiffies, deadline)) {
		if (READ_ONCE(d->preempts) >= count)
			return 0;
		msleep(1);
	}
	return -ETIMEDOUT;
}

static int fdrt_md_rollback_validation(struct fdrt_md_domain *a,
				       struct fdrt_md_domain *b,
				       int origin_cpu)
{
	static const enum fdrt_md_inject points[] = {
		FDRT_MD_INJECT_AFTER_VSPACE,
		FDRT_MD_INJECT_AFTER_MAPPINGS,
		FDRT_MD_INJECT_AFTER_OBJECTS,
		FDRT_MD_INJECT_AFTER_CONFIGURE,
	};
	unsigned long heartbeat;
	int err;

	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (err)
		return err;
	err = fdrt_md_preempt_once(a, origin_cpu);
	if (err)
		return err;
	if (!a->preempts)
		return -EIO;
	heartbeat = READ_ONCE(a->s->shared_words[8]);

	for (int round = 0; round < FDRT_MD_INJECT_ROUNDS; round++) {
		for (size_t i = 0; i < ARRAY_SIZE(points); i++) {
			err = fdrt_md_setup(b, points[i]);
			if (err != FDRT_ERR_INJECTED) {
				pr_err("FDRT: FAIL md injection round=%d point=%zu err=%d\n",
				       round, i, err);
				return err ?: -EIO;
			}
			err = fdrt_md_cleanup(b);
			if (err)
				return err;
			if (b->s || b->prog.obj.cptr || b->shared.obj.cptr) {
				pr_err("FDRT: FAIL md partial cleanup residue round=%d point=%zu\n",
				       round, i);
				return -EIO;
			}
			if (!a->s || a->s->u.state != L4H_UCTX_PREEMPTED ||
			    READ_ONCE(a->s->shared_words[8]) != heartbeat) {
				pr_err("FDRT: FAIL md first domain disturbed round=%d point=%zu\n",
				       round, i);
				return -EIO;
			}
			pr_info("FDRT: md rollback injection %d PASS\n", points[i]);
		}
	}

	WRITE_ONCE(a->s->shared_words[0], 1UL);
	err = fdrt_md_run_to_exit(a);
	if (err)
		return err;
	pr_info("FDRT: multi-domain rollback PASS\n");
	return 0;
}


static int fdrt_md_lifecycle_cycle(struct fdrt_md_domain *a,
				   struct fdrt_md_domain *b, int control_cpu)
{
	int err, err2;

	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_setup(b, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_preempt_once(a, control_cpu);
	if (!err)
		err = fdrt_md_preempt_once(b, control_cpu);
	if (!err && (a->preempts != 1 || b->preempts != 1)) {
		pr_err("FDRT: FAIL md lifecycle preempt counts %lu/%lu\n",
		       a->preempts, b->preempts);
		err = -EIO;
	}
	if (!err) {
		WRITE_ONCE(a->s->shared_words[0], 1UL);
		WRITE_ONCE(b->s->shared_words[0], 1UL);
		err = fdrt_md_run_to_exit(a);
		err2 = fdrt_md_run_to_exit(b);
		if (!err)
			err = err2;
	}
	err2 = fdrt_md_cleanup(a);
	if (!err)
		err = err2;
	err2 = fdrt_md_cleanup(b);
	if (!err)
		err = err2;
	if (!err && (a->s || b->s || a->prog.obj.cptr || a->shared.obj.cptr ||
		     b->prog.obj.cptr || b->shared.obj.cptr)) {
		pr_err("FDRT: FAIL md lifecycle cleanup residue\n");
		err = -EIO;
	}
	return err;
}

static int fdrt_md_lifecycle_stress(struct fdrt_md_domain *a,
				    struct fdrt_md_domain *b, int control_cpu)
{
	for (int cycle = 0; cycle < FDRT_MD_LIFECYCLE_CYCLES; cycle++) {
		int err = fdrt_md_lifecycle_cycle(a, b, control_cpu);

		if (err) {
			pr_err("FDRT: FAIL md lifecycle cycle=%d err=%d\n", cycle, err);
			return err;
		}
		pr_info("FDRT: md lifecycle cycle %d PASS\n", cycle);
	}
	pr_info("FDRT: multi-domain lifecycle stress PASS cycles=%d\n",
		FDRT_MD_LIFECYCLE_CYCLES);
	return 0;
}

static int fdrt_md_vspace_lending_check(int expected, const char *what)
{
	int nr = (int)l4h_bootinfo->nr_vspaces;
	unsigned long *vs;
	int n = 0, err = 0;

	vs = kcalloc(nr, sizeof(*vs), GFP_KERNEL);
	if (!vs)
		return -ENOMEM;
	l4h_vspace_put(0);
	while (n < nr && (vs[n] = l4h_vspace_get()))
		n++;
	if (n != expected) {
		pr_err("FDRT: FAIL md vspace %s count=%d expected=%d\n",
		       what, n, expected);
		err = -EIO;
	}
	for (int i = 0; i < n; i++)
		l4h_vspace_put(vs[i]);
	kfree(vs);
	return err ?: n;
}

static int fdrt_md_vspace_capacity_validation(struct fdrt_md_domain *a,
					      struct fdrt_md_domain *b, int control_cpu)
{
	int expected = (int)l4h_bootinfo->nr_vspaces - (int)nr_cpu_ids;
	int first, again, err;

	if (expected <= 0) {
		pr_err("FDRT: FAIL md vspace pool too small nr=%llu cpus=%u\n",
		       l4h_bootinfo->nr_vspaces, nr_cpu_ids);
		return -ENODEV;
	}
	first = fdrt_md_vspace_lending_check(expected, "exhaustion");
	if (first < 0)
		return first;
	pr_info("FDRT: md vspace exhaustion PASS lent=%d reserved_cpus=%u\n",
		first, nr_cpu_ids);
	again = fdrt_md_vspace_lending_check(expected, "recovery");
	if (again < 0)
		return again;
	if (again != first)
		return -EIO;
	err = fdrt_md_lifecycle_cycle(a, b, control_cpu);
	if (err) {
		pr_err("FDRT: FAIL md vspace functional recovery err=%d\n", err);
		return err;
	}
	pr_info("FDRT: multi-domain vspace capacity PASS lent=%d\n", first);
	return 0;
}


static bool fdrt_md_preempted_inactive(struct fdrt_md_domain *d)
{
	return d->s && d->s->u.state == L4H_UCTX_PREEMPTED &&
	       d->s->u.sc_vcpu < 0 && !l4h_vcpus[d->cpu].sc_owner;
}

static int fdrt_md_cancel_check_other(struct fdrt_md_domain *other,
				      unsigned long heartbeat, const char *which)
{
	if (!fdrt_md_preempted_inactive(other) ||
	    READ_ONCE(other->s->shared_words[8]) != heartbeat) {
		pr_err("FDRT: FAIL md cancel %s disturbed state=%d sc=%d owner=%px heartbeat=%lx/%lx\n",
		       which, other->s ? other->s->u.state : -1,
		       other->s ? other->s->u.sc_vcpu : -1,
		       l4h_vcpus[other->cpu].sc_owner,
		       other->s ? READ_ONCE(other->s->shared_words[8]) : 0,
		       heartbeat);
		return -EIO;
	}
	return 0;
}

static int fdrt_md_cancel_one(struct fdrt_md_domain *victim,
			      struct fdrt_md_domain *other,
			      unsigned long other_heartbeat, const char *which)
{
	if (!fdrt_md_preempted_inactive(victim)) {
		pr_err("FDRT: FAIL md cancel %s victim not inactive state=%d sc=%d owner=%px\n",
		       which, victim->s ? victim->s->u.state : -1,
		       victim->s ? victim->s->u.sc_vcpu : -1,
		       l4h_vcpus[victim->cpu].sc_owner);
		return -EIO;
	}
	if (fdrt_md_cleanup(victim))
		return -EIO;
	if (victim->s || victim->prog.obj.cptr || victim->shared.obj.cptr ||
	    l4h_vcpus[victim->cpu].sc_owner) {
		pr_err("FDRT: FAIL md cancel %s residue victim=%px owner=%px frames=%lx/%lx\n",
		       which, victim->s, l4h_vcpus[victim->cpu].sc_owner,
		       victim->prog.obj.cptr, victim->shared.obj.cptr);
		return -EIO;
	}
	if (!other)
		return 0;
	return fdrt_md_cancel_check_other(other, other_heartbeat, which);
}

static int fdrt_md_cancel_cycle(struct fdrt_md_domain *a,
				struct fdrt_md_domain *b, int control_cpu, bool reverse)
{
	struct fdrt_md_domain *first = reverse ? b : a;
	struct fdrt_md_domain *second = reverse ? a : b;
	unsigned long heartbeat_a, heartbeat_b;
	int err, err2;

	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_setup(b, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_preempt_once(a, control_cpu);
	if (!err)
		err = fdrt_md_preempt_once(b, control_cpu);
	if (err)
		goto out;
	if (a->preempts != 1 || b->preempts != 1) {
		err = -EIO;
		goto out;
	}
	heartbeat_a = READ_ONCE(a->s->shared_words[8]);
	heartbeat_b = READ_ONCE(b->s->shared_words[8]);
	err = fdrt_md_cancel_one(first, second,
				 reverse ? heartbeat_a : heartbeat_b,
				 reverse ? "reverse-first" : "forward-first");
	if (!err)
		err = fdrt_md_cancel_one(second, NULL, 0,
					 reverse ? "reverse-second" : "forward-second");
out:
	err2 = fdrt_md_cleanup(a);
	if (!err)
		err = err2;
	err2 = fdrt_md_cleanup(b);
	if (!err)
		err = err2;
	if (!err && (a->s || b->s || a->prog.obj.cptr || a->shared.obj.cptr ||
		     b->prog.obj.cptr || b->shared.obj.cptr ||
		     l4h_vcpus[a->cpu].sc_owner || l4h_vcpus[b->cpu].sc_owner)) {
		pr_err("FDRT: FAIL md cancel cycle residue\n");
		err = -EIO;
	}
	return err;
}

static int fdrt_md_cancel_validation(struct fdrt_md_domain *a,
				     struct fdrt_md_domain *b, int control_cpu)
{
	int expected = (int)l4h_bootinfo->nr_vspaces - (int)nr_cpu_ids;
	int before, after, err = 0;

	before = fdrt_md_vspace_lending_check(expected, "pre-cancel");
	if (before < 0)
		return before;
	for (int cycle = 0; cycle < FDRT_MD_CANCEL_CYCLES; cycle++) {
		bool reverse = cycle & 1;

		err = fdrt_md_cancel_cycle(a, b, control_cpu, reverse);
		if (err) {
			pr_err("FDRT: FAIL md cancel cycle=%d reverse=%d err=%d\n",
			       cycle, reverse, err);
			return err;
		}
		pr_info("FDRT: md preempted cancel cycle %d PASS reverse=%d\n",
			cycle, reverse);
	}
	after = fdrt_md_vspace_lending_check(expected, "post-cancel");
	if (after < 0)
		return after;
	if (after != before)
		return -EIO;
	pr_info("FDRT: multi-domain preempted cancel PASS cycles=%d vspaces=%d\n",
		FDRT_MD_CANCEL_CYCLES, after);
	return 0;
}

static int fdrt_md_concurrency_validation(struct fdrt_md_domain *a,
					  struct fdrt_md_domain *b, int control_cpu)
{
	int err, err2;

	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_setup(b, FDRT_MD_INJECT_NONE);
	if (err)
		return err;
	atomic_set(&fdrt_iso_claimed, 0);
	atomic_set(&fdrt_iso_released, 0);
	a->s->foreign_isolation_test = true;
	b->s->foreign_isolation_test = true;
	err = fdrt_md_start_runner(a, FDRT_MD_RUN_EXIT);
	if (!err)
		err = fdrt_md_start_runner(b, FDRT_MD_RUN_EXIT);
	if (!err)
		err = fdrt_md_wait_spinning(a);
	if (!err)
		err = fdrt_md_wait_spinning(b);
	if (!err)
		err = fdrt_md_concurrency_evidence(a, b);
	if (!err)
		err = fdrt_md_start_signaler(a, control_cpu);
	if (!err)
		err = fdrt_md_wait_signaler(a);
	if (!err)
		err = fdrt_md_wait_preempts(a, 1);
	if (!err)
		err = fdrt_md_start_signaler(b, control_cpu);
	if (!err)
		err = fdrt_md_wait_signaler(b);
	if (!err)
		err = fdrt_md_wait_preempts(b, 1);
	if (!err) {
		pr_info("FDRT: multi-domain concurrency PASS\n");
		WRITE_ONCE(a->s->shared_words[0], 1UL);
		WRITE_ONCE(b->s->shared_words[0], 1UL);
	}
	err2 = fdrt_md_wait_runner(a);
	if (!err)
		err = err2;
	err2 = fdrt_md_wait_runner(b);
	if (!err)
		err = err2;
	if (!err && atomic_read(&fdrt_iso_released) != 2) {
		pr_err("FDRT: FAIL foreign same-bit isolation releases=%d\n",
		       atomic_read(&fdrt_iso_released));
		err = -EIO;
	}
	err2 = fdrt_md_noise_drain(a);
	if (!err)
		err = err2;
	err2 = fdrt_md_noise_drain(b);
	if (!err)
		err = err2;
	if (!err && (a->preempts != 1 || b->preempts != 1)) {
		pr_err("FDRT: FAIL md preempt counts %lu/%lu\n", a->preempts, b->preempts);
		err = -EIO;
	}
	return err;
}


static bool fdrt_md_enterable(struct fdrt_md_domain *d)
{
	struct fdrt_state *s = d->s;

	return s && s->lease.state == FDRT_LEASE_CONFIGURED && !s->lease.context_present &&
	       s->u.tcb && s->u.reply && s->u.fault_ep && s->u.vspace == s->lease.root &&
	       s->u.state == L4H_UCTX_FRESH && s->u.regs_valid;
}

static int fdrt_md_quorum_validation(struct fdrt_md_domain *a,
				     struct fdrt_md_domain *b, int control_cpu)
{
	int err, err2;

	(void)control_cpu;
	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_setup(b, FDRT_MD_INJECT_AFTER_CONFIGURE);
	if (err != FDRT_ERR_INJECTED) {
		pr_err("FDRT: FAIL aggregate activation injection err=%d\n", err);
		if (!err)
			err = -EIO;
	} else {
		err = 0;
	}
	if (!err && a->s && (READ_ONCE(a->s->shared_words[1]) || READ_ONCE(a->s->shared_words[8]))) {
		pr_err("FDRT: FAIL aggregate partial activation ran a context\n");
		err = -EIO;
	}
	err2 = fdrt_md_cleanup_pair(a, b);
	if (!err)
		err = err2;
	if (err)
		return err;
	pr_info("FDRT: aggregate activation rollback PASS\n");

	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_setup(b, FDRT_MD_INJECT_NONE);
	if (!err && (!fdrt_md_enterable(a) || !fdrt_md_enterable(b))) {
		pr_err("FDRT: FAIL aggregate contexts not enterable before commit\n");
		err = -EIO;
	}
	if (!err)
		err = fdrt_md_start_runner(a, FDRT_MD_RUN_EXIT);
	if (!err)
		err = fdrt_md_start_runner(b, FDRT_MD_RUN_EXIT);
	if (!err)
		err = fdrt_md_wait_spinning(a);
	if (!err)
		err = fdrt_md_wait_spinning(b);
	if (!err)
		err = fdrt_md_concurrency_evidence(a, b);
	if (!err) {
		WRITE_ONCE(a->s->shared_words[0], 1UL);
		WRITE_ONCE(b->s->shared_words[0], 1UL);
	}
	err2 = fdrt_md_wait_runner(a);
	if (!err)
		err = err2;
	err2 = fdrt_md_wait_runner(b);
	if (!err)
		err = err2;
	err2 = fdrt_md_cleanup_pair(a, b);
	if (!err)
		err = err2;
	if (err)
		return err;
	pr_info("FDRT: aggregate multi-context quorum PASS\n");
	return 0;
}

struct fdrt_md_inactive_job {
	struct fdrt_md_domain *d;
	struct completion done;
	int result;
	unsigned long first;
	unsigned long second;
	unsigned long wrong_out;
};

static int fdrt_md_inactive_worker(void *data)
{
	struct fdrt_md_inactive_job *job = data;
	struct fdrt_md_domain *d = job->d;
	struct fdrt_state *s = d->s;
	unsigned long badge = FDRT_MD_FOREIGN_BADGE(d->id);
	unsigned long owner = FDRT_MD_FOREIGN_OWNER(d->id);
	int err = -EIO;

	job->first = 0;
	job->second = 0;
	job->wrong_out = 0;
	if (!s || l4h_this_vcpu_id() != d->cpu) {
		pr_err("FDRT: FAIL inactive worker cpu mismatch target=%d cpu=%d\n",
		       d->cpu, l4h_this_vcpu_id());
		goto out;
	}
	if (l4h_foreign_events_claim(badge, owner)) {
		pr_err("FDRT: FAIL inactive foreign claim cpu=%d\n", d->cpu);
		goto out;
	}
	if (fdrt_foreign_bits_present(d->cpu, badge) & badge) {
		pr_err("FDRT: FAIL inactive foreign baseline dirty cpu=%d bits=%lx\n",
		       d->cpu, fdrt_foreign_bits_present(d->cpu, badge));
		goto release;
	}
	l4h_signal(s->foreign_signal);
	l4h_signal(s->foreign_signal);
	msleep(20);
	l4h_poll_events();
	if (!(fdrt_foreign_bits_present(d->cpu, badge) & badge)) {
		pr_err("FDRT: FAIL inactive foreign bit lost cpu=%d bits=%lx\n",
		       d->cpu, fdrt_foreign_bits_present(d->cpu, badge));
		goto release;
	}
	if (!l4h_foreign_events_collect_owned(badge, FDRT_FOREIGN_WRONG_OWNER, &job->wrong_out) ||
	    job->wrong_out) {
		pr_err("FDRT: FAIL inactive wrong-owner collect out=%lx\n", job->wrong_out);
		goto release;
	}
	if (l4h_foreign_events_collect_owned(badge, owner, &job->first) ||
	    job->first != badge) {
		pr_err("FDRT: FAIL inactive owner collect first=%lx badge=%lx\n",
		       job->first, badge);
		goto release;
	}
	if (l4h_foreign_events_collect_owned(badge, owner, &job->second) || job->second) {
		pr_err("FDRT: FAIL inactive duplicate collect second=%lx\n", job->second);
		goto release;
	}
	err = 0;
release:
	if (l4h_foreign_events_release(badge, owner) && !err)
		err = -EIO;
out:
	job->result = err;
	complete(&job->done);
	fdrt_kthread_wait_stop();
	return 0;
}

static int fdrt_md_inactive_validation(struct fdrt_md_domain *a, int control_cpu)
{
	struct fdrt_md_inactive_job job;
	struct task_struct *t;
	int err, err2;

	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (err)
		return err;
	init_completion(&job.done);
	job.d = a;
	job.result = -EIO;
	t = kthread_create(fdrt_md_inactive_worker, &job, "fdrt_md_inactive");
	if (IS_ERR(t))
		err = PTR_ERR(t);
	else {
		kthread_bind(t, a->cpu);
		wake_up_process(t);
		if (!wait_for_completion_timeout(&job.done, FDRT_MD_TIMEOUT))
			err = -ETIMEDOUT;
		else
			err = job.result;
		kthread_stop(t);
	}
	err2 = fdrt_md_cleanup(a);
	if (!err)
		err = err2;
	if (err)
		return err;
	pr_info("FDRT: inactive foreign retention/coalescing PASS wakeup=validation-only-fail-closed control=%d\n",
		control_cpu);
	return 0;
}

struct fdrt_md_callback_job {
	struct fdrt_md_domain *d;
	struct completion done;
	int result;
};

static int fdrt_md_callback_worker(void *data)
{
	struct fdrt_md_callback_job *job = data;
	struct fdrt_md_domain *d = job->d;
	int err = 0;

	msleep(30);
	if (!d->s || !d->s->shared_words) {
		pr_err("FDRT: FAIL hostcall callback memory missing\n");
		err = -EIO;
	} else {
		WRITE_ONCE(d->s->shared_words[11], d->magic ^ 0xcb11);
		if (READ_ONCE(d->s->shared_words[11]) != (d->magic ^ 0xcb11)) {
			pr_err("FDRT: FAIL hostcall callback memory mismatch\n");
			err = -EIO;
		}
	}
	d->callback_complete_seq = atomic_inc_return(&fdrt_md_order_next);
	complete(&d->callback_done);
	job->result = err;
	complete(&job->done);
	fdrt_kthread_wait_stop();
	return 0;
}

static int fdrt_md_hostcall_cancel_validation(struct fdrt_md_domain *a, int control_cpu)
{
	struct fdrt_md_callback_job job;
	struct task_struct *t = NULL;
	int err, err2;

	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_start_runner(a, FDRT_MD_RUN_EXIT);
	if (!err)
		err = fdrt_md_wait_spinning(a);
	if (!err) {
		init_completion(&job.done);
		job.d = a;
		job.result = -EIO;
		t = kthread_create(fdrt_md_callback_worker, &job, "fdrt_md_hostcb");
		if (IS_ERR(t)) {
			err = PTR_ERR(t);
			t = NULL;
		} else {
			kthread_bind(t, control_cpu);
			atomic_set(&a->callback_armed, 1);
			wake_up_process(t);
			WRITE_ONCE(a->s->shared_words[0], 1UL);
		}
	}
	if (!err)
		err = fdrt_md_wait_runner(a);
	if (!err && (!a->s || a->s->u.stop != L4H_STOP_SYSCALL)) {
		pr_err("FDRT: FAIL hostcall syscall evidence missing stop=%d\n",
		       a->s ? a->s->u.stop : -1);
		err = -EIO;
	}
	if (!err) {
		a->cancel_request_seq = atomic_inc_return(&fdrt_md_order_next);
		err = fdrt_md_cleanup(a);
	}
	if (!err && (!a->callback_complete_seq ||
		     a->cancel_request_seq >= a->callback_complete_seq ||
		     a->cleanup_after_callback_seq <= a->callback_complete_seq)) {
		pr_err("FDRT: FAIL hostcall cleanup ordering cancel=%lu callback=%lu cleanup=%lu\n",
		       a->cancel_request_seq, a->callback_complete_seq,
		       a->cleanup_after_callback_seq);
		err = -EIO;
	}
	if (t) {
		if (!wait_for_completion_timeout(&job.done, FDRT_MD_TIMEOUT) && !err)
			err = -ETIMEDOUT;
		else if (!err)
			err = job.result;
		kthread_stop(t);
	}
	err2 = fdrt_md_cleanup(a);
	if (!err)
		err = err2;
	if (err)
		return err;
	pr_info("FDRT: hostcall cancel callback-before-cleanup PASS\n");
	return 0;
}

static int fdrt_md_faulted_cancel_validation(struct fdrt_md_domain *a, int control_cpu)
{
	int err, err2;

	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_preempt_once(a, control_cpu);
	if (!err) {
		WRITE_ONCE(a->s->shared_words[0], 2UL);
		err = fdrt_md_start_runner(a, FDRT_MD_RUN_FAULT);
	}
	if (!err)
		err = fdrt_md_wait_runner(a);
	if (!err && (!a->s || a->s->u.state != L4H_UCTX_FAULTED ||
		     a->s->u.stop != L4H_STOP_EXCEPTION || a->s->u.exc_number != 6)) {
		pr_err("FDRT: FAIL faulted cancel state state=%d stop=%d exc=%lx\n",
		       a->s ? a->s->u.state : -1, a->s ? a->s->u.stop : -1,
		       a->s ? a->s->u.exc_number : 0);
		err = -EIO;
	}
	if (!err)
		err = fdrt_md_cleanup(a);
	err2 = fdrt_md_cleanup(a);
	if (!err)
		err = err2;
	if (err)
		return err;
	pr_info("FDRT: queued fault cancel/destroy PASS\n");
	return 0;
}


enum fdrt_md_op_kind {
	FDRT_MD_OP_STOP,
	FDRT_MD_OP_RESUME,
	FDRT_MD_OP_DESTROY,
};

struct fdrt_md_op_job {
	struct fdrt_md_domain *d;
	enum fdrt_md_op_kind op;
	atomic_t *start;
	atomic_t *arrived;
	struct completion done;
	int result;
};

static DEFINE_MUTEX(fdrt_md_ops_lock);

static int fdrt_md_op_worker(void *data)
{
	struct fdrt_md_op_job *job = data;
	struct fdrt_md_domain *d = job->d;
	struct fdrt_state *s = d->s;
	unsigned long deadline = jiffies + FDRT_MD_TIMEOUT;
	int err = -EIO;

	while (!atomic_read(job->start) && time_before(jiffies, deadline))
		cond_resched();
	if (!atomic_read(job->start))
		goto out;
	atomic_inc(job->arrived);
	while (atomic_read(job->arrived) < 4 && time_before(jiffies, deadline))
		cond_resched();
	if (atomic_read(job->arrived) < 4)
		goto out;
	if (!s || l4h_this_vcpu_id() != d->cpu)
		goto out;
	mutex_lock(&fdrt_md_ops_lock);
	switch (job->op) {
	case FDRT_MD_OP_STOP:
		err = fdrt_lease_stop(s, &s->lease.h);
		break;
	case FDRT_MD_OP_RESUME:
		err = fdrt_lease_resume(s, &s->lease.h);
		break;
	case FDRT_MD_OP_DESTROY:
		err = fdrt_lease_destroy(s, &s->lease.h, s->lease.h.revoke_token);
		break;
	}
	mutex_unlock(&fdrt_md_ops_lock);
out:
	job->result = err;
	complete(&job->done);
	fdrt_kthread_wait_stop();
	return 0;
}

static bool fdrt_md_op_acceptable(int err)
{
	return !err || err == -EINVAL || err == -EBUSY;
}

static int fdrt_md_concurrent_ops_validation(struct fdrt_md_domain *a, int control_cpu)
{
	struct fdrt_md_op_job jobs[4];
	struct task_struct *threads[4] = { NULL, NULL, NULL, NULL };
	atomic_t start = ATOMIC_INIT(0);
	atomic_t arrived = ATOMIC_INIT(0);
	int err, err2;

	err = fdrt_md_setup(a, FDRT_MD_INJECT_NONE);
	if (!err)
		err = fdrt_md_preempt_once(a, control_cpu);
	if (err)
		goto out_cleanup;
	for (int i = 0; i < 4; i++) {
		jobs[i].d = a;
		jobs[i].op = i == 0 ? FDRT_MD_OP_STOP : i == 1 ? FDRT_MD_OP_RESUME : FDRT_MD_OP_DESTROY;
		jobs[i].start = &start;
		jobs[i].arrived = &arrived;
		jobs[i].result = -EIO;
		init_completion(&jobs[i].done);
		threads[i] = kthread_create(fdrt_md_op_worker, &jobs[i], "fdrt_md_op%d", i);
		if (IS_ERR(threads[i])) {
			err = PTR_ERR(threads[i]);
			threads[i] = NULL;
			break;
		}
		kthread_bind(threads[i], a->cpu);
		wake_up_process(threads[i]);
	}
	if (!err) {
		atomic_set(&start, 1);
		for (int i = 0; i < 4; i++) {
			if (!threads[i])
				continue;
			if (!wait_for_completion_timeout(&jobs[i].done, FDRT_MD_TIMEOUT))
				err = -ETIMEDOUT;
		}
	}
	for (int i = 0; i < 4; i++)
		if (threads[i])
			kthread_stop(threads[i]);
	if (!err) {
		int destroy_success = !jobs[2].result + !jobs[3].result;
		int destroy_rejected = fdrt_md_op_acceptable(jobs[2].result) +
			fdrt_md_op_acceptable(jobs[3].result);

		if (!fdrt_md_op_acceptable(jobs[0].result) ||
		    !fdrt_md_op_acceptable(jobs[1].result) ||
		    destroy_success != 1 || destroy_rejected != 2) {
			pr_err("FDRT: FAIL concurrent stop/resume/destroy results=%d/%d/%d/%d\n",
			       jobs[0].result, jobs[1].result, jobs[2].result, jobs[3].result);
			err = -EIO;
		} else if (!a->s || !a->s->lease.released || a->s->lease.nr_frames ||
			   !a->s->lease.revoked) {
			pr_err("FDRT: FAIL concurrent destroy residue released=%d frames=%u revoked=%d\n",
			       a->s ? a->s->lease.released : -1, a->s ? a->s->lease.nr_frames : 0,
			       a->s ? a->s->lease.revoked : -1);
			err = -EIO;
		}
	}
out_cleanup:
	err2 = fdrt_md_cleanup(a);
	if (!err)
		err = err2;
	if (err)
		return err;
	pr_info("FDRT: concurrent stop/resume/destroy PASS stop=%d resume=%d destroy=%d/%d\n",
		jobs[0].result, jobs[1].result, jobs[2].result, jobs[3].result);
	return 0;
}

static void fdrt_md_init_domain(struct fdrt_md_domain *d, int id, int cpu,
				unsigned long magic)
{
	memset(d, 0, sizeof(*d));
	d->id = id;
	d->cpu = cpu;
	d->magic = magic;
	init_completion(&d->run_done);
	init_completion(&d->sig_done);
	init_completion(&d->cleanup_done);
	init_completion(&d->noise_done);
	init_completion(&d->callback_done);
}

struct fdrt_md_job {
	struct completion done;
	int result;
};

static int fdrt_md_orchestrator(void *data)
{
	struct fdrt_md_job *job = data;
	struct fdrt_md_domain a, b;
	int control_cpu = l4h_this_vcpu_id();
	int foreign0 = -1, foreign1 = -1, c;
	int err, cleanup_err = 0;

	for_each_online_cpu(c) {
		if (c == control_cpu)
			continue;
		if (foreign0 < 0)
			foreign0 = c;
		else if (foreign1 < 0) {
			foreign1 = c;
			break;
		}
	}
	if (foreign1 < 0) {
		pr_err("FDRT: FAIL multi-domain requires a control vCPU plus two foreign vCPUs\n");
		job->result = -ENODEV;
		complete(&job->done);
		fdrt_kthread_wait_stop();
		return 0;
	}
	fdrt_md_init_domain(&a, 0, foreign0, FDRT_MD_MAGIC0);
	fdrt_md_init_domain(&b, 1, foreign1, FDRT_MD_MAGIC1);

	err = fdrt_md_lifecycle_stress(&a, &b, control_cpu);
	if (!err)
		err = fdrt_md_vspace_capacity_validation(&a, &b, control_cpu);
	if (!err)
		err = fdrt_md_cancel_validation(&a, &b, control_cpu);
	if (!err)
		err = fdrt_md_rollback_validation(&a, &b, control_cpu);
	cleanup_err = fdrt_md_cleanup_pair(&a, &b);
	if (!err)
		err = cleanup_err;
	cleanup_err = 0;
	if (!err)
		err = fdrt_md_concurrency_validation(&a, &b, control_cpu);
	cleanup_err = fdrt_md_cleanup_pair(&a, &b);
	if (a.s || b.s)
		cleanup_err = -EIO;
	if (!err)
		err = cleanup_err;
	if (!err)
		err = fdrt_md_quorum_validation(&a, &b, control_cpu);
	if (!err)
		err = fdrt_md_inactive_validation(&a, control_cpu);
	if (!err)
		err = fdrt_md_hostcall_cancel_validation(&a, control_cpu);
	if (!err)
		err = fdrt_md_faulted_cancel_validation(&a, control_cpu);
	if (!err)
		err = fdrt_md_concurrent_ops_validation(&a, control_cpu);
	cleanup_err = fdrt_md_cleanup_pair(&a, &b);
	if (a.s || b.s)
		cleanup_err = -EIO;
	if (!err)
		err = cleanup_err;
	if (!err)
		pr_info("FDRT: multi-domain PASS\n");
	job->result = err;
	complete(&job->done);
	fdrt_kthread_wait_stop();
	return 0;
}

static int fdrt_md_validate(void)
{
	struct fdrt_md_job job;
	struct task_struct *t;
	int control_cpu = -1, c;
	int err;

	for_each_online_cpu(c) {
		control_cpu = c;
		break;
	}
	if (control_cpu < 0)
		return -ENODEV;
	init_completion(&job.done);
	job.result = -EIO;
	t = kthread_create(fdrt_md_orchestrator, &job, "fdrt_md_ctl");
	if (IS_ERR(t))
		return PTR_ERR(t);
	kthread_bind(t, control_cpu);
	wake_up_process(t);
	wait_for_completion_timeout(&job.done, FDRT_MD_TIMEOUT * 4);
	err = job.result;
	kthread_stop(t);
	return err;
}

static int __init fdrt_init(void)
{
	struct fdrt_frame prog = { 0 }, zero = { 0 }, shared = { 0 };
	struct fdrt_state *s;
	unsigned long after_getpid, abi_sync, ud2_ip, ud2_fault_ip;
	bool pinned = false;
	int err;

	s = kzalloc(sizeof(*s), GFP_KERNEL);
	if (s) {
		s->u.fault_ep_vcpu = -1;
		s->u.sc_vcpu = -1;
		s->signal_cpu = -1;
		spin_lock_init(&s->signal_lock);
	}
	if (!s) {
		err = -ENOMEM;
		goto out_no_state;
	}
	s->fpu_size = l4h_fpu_state_size();
	s->fpu = kzalloc(s->fpu_size, GFP_KERNEL);
	if (!s->fpu)
		err = -ENOMEM;
	else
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
	abi_sync = FDRT_USER_VA + (fdrt_user_abi_sync - fdrt_user_prog);
	ud2_ip = FDRT_USER_VA + (fdrt_user_ud2 - fdrt_user_prog);
	ud2_fault_ip = FDRT_USER_VA + (fdrt_user_ud2_fault - fdrt_user_prog);

	err = fdrt_lease_create(s, FDRT_LEASE_QUOTA_SINGLE);
	if (err)
		goto out;
	err = fdrt_lease_map_frame(s, &s->lease.h, &prog, FDRT_USER_VA, L4H_PROT_READ | L4H_PROT_EXEC);
	if (!err)
		err = fdrt_lease_map_frame(s, &s->lease.h, &shared, FDRT_SHARED_VA, L4H_PROT_READ | L4H_PROT_WRITE);
	if (!err)
		err = fdrt_lease_protect_frame(s, &s->lease.h, &shared, FDRT_SHARED_VA, L4H_PROT_READ);
	if (!err)
		err = fdrt_lease_protect_frame(s, &s->lease.h, &shared, FDRT_SHARED_VA, L4H_PROT_READ | L4H_PROT_WRITE);
	if (!err)
		err = fdrt_lease_map_frame(s, &s->lease.h, &zero, FDRT_FAULT_VA,
					   L4H_PROT_READ | L4H_PROT_WRITE);
	if (!err)
		err = fdrt_lease_protect_frame(s, &s->lease.h, &zero, FDRT_FAULT_VA, L4H_PROT_READ);
	if (!err)
		err = fdrt_lease_protect_frame(s, &s->lease.h, &zero, FDRT_FAULT_VA,
					       L4H_PROT_READ | L4H_PROT_WRITE);
	if (!err)
		err = fdrt_lease_unmap_frame(s, &s->lease.h, &zero);
	if (!err)
		err = fdrt_lease_map_frame(s, &s->lease.h, &zero, FDRT_FAULT_VA,
					   L4H_PROT_READ | L4H_PROT_WRITE);
	if (!err)
		err = fdrt_lease_protect_frame(s, &s->lease.h, &zero, FDRT_FAULT_VA, L4H_PROT_READ);
	if (!err)
		pr_info("FDRT: lease memory ops PASS\n");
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

	err = fdrt_lease_negative_tests(s);
	if (!err) {
		preempt_disable();
		pinned = true;
		err = fdrt_prepare_context(s, l4h_this_vcpu_id(), true);
	}
	if (!err)
		err = fdrt_foreign_negative_tests(s);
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
	if (!err) {
		s->foreign_signal = fdrt_slot(s);
		if (!s->foreign_signal)
			err = -ENOMEM;
		else {
			err = l4h_cnode_mint(s->foreign_signal, 64,
					     L4H_SLOT_VCPU(s->cpu) + L4H_VCPU_NTFN, L4H_ROOT_DEPTH,
					     L4H_RIGHT_WRITE, FDRT_SD_FOREIGN_BADGE);
			if (!err)
				s->slot_filled[s->nr_slots - 1] = true;
			else
				err = -EIO;
		}
	}
	if (!err)
		err = fdrt_foreign_claim(s, FDRT_SD_FOREIGN_BADGE, FDRT_SD_FOREIGN_OWNER);
	if (!err && l4h_tcb_configure_user(s->u.tcb, l4h_empty_cnode_cptr(), s->vspace))
		err = -EIO;
	if (!err)
		err = fdrt_lease_enter(s, &s->lease.h, &s->u);
	if (!err)
		err = fdrt_run_loop(s, &zero, &shared, after_getpid, abi_sync,
					 FDRT_USER_VA + (fdrt_user_spin - fdrt_user_prog),
					 FDRT_USER_VA + (fdrt_user_spin_end - fdrt_user_prog),
					 ud2_ip, ud2_fault_ip);
	if (!err && fdrt_lease_stop(s, &s->lease.h))
		err = -EIO;
	fdrt_restore_timer(s);
	{
		int release_err = fdrt_foreign_release(s, FDRT_SD_FOREIGN_BADGE);

		if (release_err && !err)
			err = release_err;
	}
	if (pinned) {
		fdrt_disarm_signaler(s);
		if (!err)
			pr_info("FDRT: lease inspect PASS id=%u generation=%u state=%u mappings=%u root=%lx\n",
				s->lease.h.lease_id, s->lease.h.generation, s->lease.state,
				s->lease.mappings, s->lease.root);
		if (s->lease.h.lease_id && !s->lease.released) {
			int destroy_err = fdrt_lease_destroy(s, &s->lease.h, s->lease.h.revoke_token);

			if (destroy_err && !err)
				err = destroy_err;
		}
		preempt_enable();
		pinned = false;
	}
	if (s->signaler)
		kthread_stop(s->signaler);

out:
	if (!pinned && s->lease.h.lease_id && !s->lease.released) {
		fdrt_disarm_signaler(s);
		fdrt_lease_destroy(s, &s->lease.h, s->lease.h.revoke_token);
	}
	fdrt_frame_put(&shared);
	fdrt_frame_put(&zero);
	fdrt_frame_put(&prog);
	fdrt_cleanup(s);
	kfree(s->fpu);
	kfree(s);
	if (!err)
		err = fdrt_md_validate();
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

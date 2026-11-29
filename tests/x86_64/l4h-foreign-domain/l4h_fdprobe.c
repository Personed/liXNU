// SPDX-License-Identifier: GPL-2.0-only
/*
 * x86_64 L4H foreign-domain capability probe.
 *
 * This is a fail-closed provider-capability artifact, not XNU integration and
 * not a complete foreign-kernel domain.  It uses only exports visible to an
 * external module: no direct libsel4 calls, no upstream test-only interrupts-off
 * harness, and no assumption that independent VSpace ownership, priority
 * scheduling, or cross-vCPU interruption already exists.
 */
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/smp.h>
#include <l4h_sys.h>
#include <l4h_caps.h>
#include <l4h_vspace.h>

#define L4H_TCB_FLAG_FPU_DISABLED	1UL
#define L4H_TCB_FLAG_TRAP_SYSCALLS	2UL

struct fdprobe_state {
	struct l4h_obj endpoint;
	struct l4h_obj reply;
	struct l4h_obj tcb;
	unsigned long fault_ep;
	unsigned long vspace;
	unsigned long badge;
	unsigned int generation;
	bool endpoint_valid;
	bool reply_valid;
	bool tcb_valid;
	bool fault_ep_valid;
	bool fault_ep_minted;
	bool configured;
};

static void fdprobe_cleanup(struct fdprobe_state *s)
{
	if (s->configured)
		l4h_tcb_suspend(s->tcb.cptr);
	if (s->fault_ep_valid) {
		if (s->fault_ep_minted)
			l4h_slot_delete(s->fault_ep);
		else
			l4h_slot_free(s->fault_ep);
		s->fault_ep_valid = false;
		s->fault_ep_minted = false;
	}
	if (s->tcb_valid) {
		l4h_obj_free(&s->tcb);
		s->tcb_valid = false;
	}
	if (s->reply_valid) {
		l4h_obj_free(&s->reply);
		s->reply_valid = false;
	}
	if (s->endpoint_valid) {
		l4h_obj_free(&s->endpoint);
		s->endpoint_valid = false;
	}
	if (s->vspace) {
		l4h_vspace_put(s->vspace);
		s->vspace = 0;
	}
	s->generation++;
}

static int __init l4h_fdprobe_init(void)
{
	struct fdprobe_state s = { .generation = 1 };
	unsigned long cspace;
	int cpu = smp_processor_id();
	int err;

	s.vspace = l4h_vspace_get();
	if (!s.vspace) {
		pr_err("l4h_fdprobe: FAIL closed: no borrowable process VSpace\n");
		return -ENOMEM;
	}
	if (l4h_obj_alloc(L4H_OBJ_ENDPOINT, 0, &s.endpoint))
		goto enomem;
	s.endpoint_valid = true;
	if (l4h_obj_alloc(L4H_OBJ_REPLY, 0, &s.reply))
		goto enomem;
	s.reply_valid = true;
	if (l4h_obj_alloc(L4H_OBJ_TCB, 0, &s.tcb))
		goto enomem;
	s.tcb_valid = true;

	s.fault_ep = l4h_slot_alloc();
	if (!s.fault_ep)
		goto enomem;
	s.fault_ep_valid = true;
	s.badge = l4h_uctx_alloc_badge();
	if (!s.badge) {
		err = -EINVAL;
		goto fail;
	}
	err = l4h_cnode_mint(s.fault_ep, 64, s.endpoint.cptr, 64,
			     L4H_RIGHTS_ALL, s.badge);
	if (err)
		goto fail;
	s.fault_ep_minted = true;

	cspace = l4h_empty_cnode_cptr();
	err = l4h_tcb_configure_user(s.tcb.cptr, cspace, s.vspace);
	if (err)
		goto fail;
	s.configured = true;
	err = l4h_tcb_set_space(s.tcb.cptr, s.fault_ep, cspace, s.vspace);
	if (err)
		goto fail;
	err = l4h_tcb_set_flags(s.tcb.cptr, L4H_TCB_FLAG_FPU_DISABLED,
				L4H_TCB_FLAG_TRAP_SYSCALLS);
	if (err)
		goto fail;

	pr_info("l4h_fdprobe: PASS capability-probe cpu=%d vcpu=%d vspace=%lx badge=%lx provider=%lx fpu_bytes=%lu generation=%u\n",
		cpu, l4h_this_vcpu_id(), s.vspace, s.badge,
		l4h_provider_features(), l4h_fpu_state_size(), s.generation);
	fdprobe_cleanup(&s);
	return 0;

enomem:
	err = -ENOMEM;
fail:
	pr_err("l4h_fdprobe: FAIL closed err=%d generation=%u\n", err, s.generation);
	fdprobe_cleanup(&s);
	return err;
}

static void __exit l4h_fdprobe_exit(void)
{
}

module_init(l4h_fdprobe_init);
module_exit(l4h_fdprobe_exit);
MODULE_DESCRIPTION("x86_64 L4H foreign-domain provider capability probe");
MODULE_LICENSE("GPL");

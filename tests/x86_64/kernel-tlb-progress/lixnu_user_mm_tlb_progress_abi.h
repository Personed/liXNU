/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LIXNU_USER_MM_TLB_PROGRESS_ABI_H
#define LIXNU_USER_MM_TLB_PROGRESS_ABI_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define LIXNU_USER_MM_TLB_IOCTL_MAGIC 0xb7

struct lixnu_user_mm_tlb_request {
	__u64 address;
	__u32 owner_pid;
	__u32 owner_cpu;
	__u32 target_cpu;
	__u32 reserved;
};

struct lixnu_user_mm_tlb_status {
	__u32 target_ready;
	__u32 irq_off;
	__u32 owner_started;
	__u32 call_ipi_vector;
	__u32 target_done;
	__s32 target_error;
	__u32 owner_cpu;
	__u32 target_cpu;
	__s32 freed_tables;
	__u32 reserved;
	__u64 irq_off_window_ns;
	__u64 irq_off_window_end_monotonic_ns;
};

#define LIXNU_USER_MM_TLB_RESET \
	_IO(LIXNU_USER_MM_TLB_IOCTL_MAGIC, 0)
#define LIXNU_USER_MM_TLB_TARGET \
	_IOW(LIXNU_USER_MM_TLB_IOCTL_MAGIC, 1, struct lixnu_user_mm_tlb_request)
#define LIXNU_USER_MM_TLB_START_OWNER \
	_IO(LIXNU_USER_MM_TLB_IOCTL_MAGIC, 2)
#define LIXNU_USER_MM_TLB_GET_STATUS \
	_IOR(LIXNU_USER_MM_TLB_IOCTL_MAGIC, 3, struct lixnu_user_mm_tlb_status)

#endif

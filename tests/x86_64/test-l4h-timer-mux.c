// SPDX-License-Identifier: GPL-2.0-only
#include "l4h-timer-mux-model.h"

#include <assert.h>
#include <stdio.h>

static void test_preserve_linux_deadline(void)
{
	struct l4h_timer_mux mux = { 0 };

	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_LINUX, 10, 1, 0));
	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_FOREIGN_A, 15, 1, 0));
	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_FOREIGN_B, 12, 1, 0));
	assert(l4h_timer_mux_next(&mux) == 10);

	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_PROVIDER_WAIT, 8, 1, 0));
	assert(l4h_timer_mux_next(&mux) == 8);
	assert(l4h_timer_mux_cancel(&mux, L4H_TIMER_PROVIDER_WAIT, 1, 7) == L4H_TIMER_CANCELED);
	assert(l4h_timer_mux_next(&mux) == 10);

	/* A late badge from the canceled wait leaves Linux armed. */
	assert(l4h_timer_mux_advance(&mux, 8));
	assert(!l4h_timer_mux_pending(&mux, L4H_TIMER_PROVIDER_WAIT));
	assert(!l4h_timer_mux_pending(&mux, L4H_TIMER_LINUX));
	assert(l4h_timer_mux_next(&mux) == 10);
	assert(l4h_timer_mux_cancel(&mux, L4H_TIMER_FOREIGN_B, 1, 9) == L4H_TIMER_CANCELED);
	assert(l4h_timer_mux_next(&mux) == 10);

	/* A new wait samples time at the Linux deadline, before any timer wake. */
	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_PROVIDER_WAIT, 6, 2, 10));
	assert(l4h_timer_mux_pending(&mux, L4H_TIMER_LINUX) == 1);
	assert(l4h_timer_mux_pending(&mux, L4H_TIMER_PROVIDER_WAIT) == 2);
	assert(l4h_timer_mux_next(&mux) == 15);
	assert(l4h_timer_mux_ack(&mux, L4H_TIMER_PROVIDER_WAIT, 2));
	assert(l4h_timer_mux_pending(&mux, L4H_TIMER_LINUX) == 1);
	assert(l4h_timer_mux_ack(&mux, L4H_TIMER_LINUX, 1));
	assert(l4h_timer_mux_advance(&mux, 15));
	assert(l4h_timer_mux_pending(&mux, L4H_TIMER_FOREIGN_A) == 1);
	assert(!l4h_timer_mux_pending(&mux, L4H_TIMER_FOREIGN_B));
	assert(l4h_timer_mux_ack(&mux, L4H_TIMER_FOREIGN_A, 1));
	assert(!l4h_timer_mux_next(&mux));
}

static void test_equal_deadlines(void)
{
	struct l4h_timer_mux mux = { 0 };
	unsigned int client;

	for (client = 0; client < L4H_TIMER_CLIENT_COUNT; client++)
		assert(l4h_timer_mux_arm(&mux, client, 50, 1, 0));
	assert(l4h_timer_mux_next(&mux) == 50);
	assert(l4h_timer_mux_advance(&mux, 49));
	for (client = 0; client < L4H_TIMER_CLIENT_COUNT; client++) {
		assert(!l4h_timer_mux_pending(&mux, client));
		assert(!l4h_timer_mux_ack(&mux, client, 1));
	}

	assert(l4h_timer_mux_cancel(&mux, L4H_TIMER_FOREIGN_A, 1, 50) ==
	       L4H_TIMER_CANCEL_EXPIRED);
	assert(!l4h_timer_mux_next(&mux));
	for (client = 0; client < L4H_TIMER_CLIENT_COUNT; client++)
		assert(l4h_timer_mux_pending(&mux, client) == 1);

	for (client = 0; client < L4H_TIMER_CLIENT_COUNT; client++) {
		assert(l4h_timer_mux_pending(&mux, client) == 1);
		assert(l4h_timer_mux_ack(&mux, client, 1));
		assert(l4h_timer_mux_advance(&mux, 50));
		assert(!l4h_timer_mux_pending(&mux, client));
		assert(!l4h_timer_mux_ack(&mux, client, 1));
	}
}

static void test_cancel_and_ack_generation(void)
{
	struct l4h_timer_mux mux = { 0 };
	unsigned int foreign = L4H_TIMER_FOREIGN_A;

	assert(l4h_timer_mux_arm(&mux, foreign, 10, 1, 0));
	assert(l4h_timer_mux_arm(&mux, foreign, 10, 1, 1));
	assert(!l4h_timer_mux_arm(&mux, foreign, 15, 1, 1));
	assert(!l4h_timer_mux_arm(&mux, foreign, 15, 2, 1));
	assert(l4h_timer_mux_next(&mux) == 10);
	assert(l4h_timer_mux_cancel(&mux, foreign, 1, 9) == L4H_TIMER_CANCELED);
	assert(!l4h_timer_mux_arm(&mux, foreign, 20, 1, 9));
	assert(l4h_timer_mux_arm(&mux, foreign, 20, 2, 9));

	/* The canceled generation's badge can arrive after rearming. */
	assert(l4h_timer_mux_advance(&mux, 10));
	assert(!l4h_timer_mux_pending(&mux, foreign));
	assert(l4h_timer_mux_next(&mux) == 20);
	assert(l4h_timer_mux_cancel(&mux, foreign, 1, 19) == L4H_TIMER_CANCEL_REJECTED);
	assert(l4h_timer_mux_next(&mux) == 20);

	/* Cancellation samples the clock even if the timer badge has not arrived. */
	assert(l4h_timer_mux_cancel(&mux, foreign, 2, 20) == L4H_TIMER_CANCEL_EXPIRED);
	assert(l4h_timer_mux_pending(&mux, foreign) == 2);
	assert(l4h_timer_mux_arm(&mux, foreign, 20, 2, 20));
	assert(!l4h_timer_mux_arm(&mux, foreign, 30, 3, 20));
	assert(!l4h_timer_mux_ack(&mux, foreign, 1));
	assert(l4h_timer_mux_cancel(&mux, foreign, 2, 21) == L4H_TIMER_CANCEL_EXPIRED);
	assert(l4h_timer_mux_ack(&mux, foreign, 2));
	assert(!l4h_timer_mux_pending(&mux, foreign));
	assert(!l4h_timer_mux_arm(&mux, foreign, 30, 2, 21));
	assert(l4h_timer_mux_arm(&mux, foreign, 30, 3, 21));
}

static void test_delayed_wake(void)
{
	struct l4h_timer_mux mux = { 0 };

	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_LINUX, 30, 1, 0));
	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_PROVIDER_WAIT, 10, 1, 0));
	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_FOREIGN_A, 25, 1, 0));
	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_FOREIGN_B, 17, 1, 0));

	/* One wake after several deadlines keeps every due generation pending. */
	assert(l4h_timer_mux_advance(&mux, 26));
	assert(l4h_timer_mux_pending(&mux, L4H_TIMER_PROVIDER_WAIT) == 1);
	assert(l4h_timer_mux_pending(&mux, L4H_TIMER_FOREIGN_A) == 1);
	assert(l4h_timer_mux_pending(&mux, L4H_TIMER_FOREIGN_B) == 1);
	assert(!l4h_timer_mux_pending(&mux, L4H_TIMER_LINUX));
	assert(l4h_timer_mux_next(&mux) == 30);

	assert(l4h_timer_mux_advance(&mux, 45));
	assert(!l4h_timer_mux_next(&mux));
	assert(l4h_timer_mux_ack(&mux, L4H_TIMER_LINUX, 1));
	assert(l4h_timer_mux_ack(&mux, L4H_TIMER_FOREIGN_B, 1));
	assert(l4h_timer_mux_ack(&mux, L4H_TIMER_PROVIDER_WAIT, 1));
	assert(l4h_timer_mux_ack(&mux, L4H_TIMER_FOREIGN_A, 1));
}

static void test_clock_and_input_bounds(void)
{
	struct l4h_timer_mux mux = { 0 };

	assert(!l4h_timer_mux_arm(&mux, L4H_TIMER_LINUX, 0, 0, 0));
	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_LINUX, 0, 1, 0));
	assert(l4h_timer_mux_ack(&mux, L4H_TIMER_LINUX, 1));
	assert(l4h_timer_mux_arm(&mux, L4H_TIMER_LINUX, UINT64_MAX, UINT64_MAX, UINT64_MAX - 1));
	assert(!l4h_timer_mux_advance(&mux, 0));
	assert(!l4h_timer_mux_arm(&mux, L4H_TIMER_FOREIGN_A, 1, 1, 0));
	assert(l4h_timer_mux_cancel(&mux, L4H_TIMER_LINUX, UINT64_MAX, 0) == L4H_TIMER_CANCEL_REJECTED);

	assert(!l4h_timer_mux_arm(&mux, L4H_TIMER_CLIENT_COUNT, 1, 1, UINT64_MAX));
	assert(l4h_timer_mux_cancel(&mux, L4H_TIMER_CLIENT_COUNT, 1, UINT64_MAX) ==
	       L4H_TIMER_CANCEL_REJECTED);
	assert(!l4h_timer_mux_pending(&mux, L4H_TIMER_CLIENT_COUNT));
	assert(!l4h_timer_mux_ack(&mux, L4H_TIMER_CLIENT_COUNT, 1));
	assert(l4h_timer_mux_next(&mux) == UINT64_MAX);
	assert(l4h_timer_mux_advance(&mux, UINT64_MAX));
	assert(l4h_timer_mux_ack(&mux, L4H_TIMER_LINUX, UINT64_MAX));
	assert(!l4h_timer_mux_arm(&mux, L4H_TIMER_LINUX, UINT64_MAX, 1, UINT64_MAX));
}

static void test_repeated_ordering(void)
{
	struct l4h_timer_mux mux = { 0 };
	uint64_t generation;

	for (generation = 1; generation <= 4096; generation++) {
		uint64_t now = generation * 10;
		uint64_t linux_due = now + 4;
		uint64_t foreign_due = now + 2 + generation % 5;

		assert(l4h_timer_mux_arm(&mux, L4H_TIMER_LINUX, linux_due, generation, now));
		assert(l4h_timer_mux_arm(&mux, L4H_TIMER_FOREIGN_A, foreign_due, generation, now));
		assert(l4h_timer_mux_next(&mux) == (linux_due < foreign_due ? linux_due : foreign_due));
		if (foreign_due < linux_due) {
			assert(l4h_timer_mux_advance(&mux, foreign_due));
			assert(l4h_timer_mux_pending(&mux, L4H_TIMER_FOREIGN_A) == generation);
			assert(!l4h_timer_mux_pending(&mux, L4H_TIMER_LINUX));
			assert(l4h_timer_mux_next(&mux) == linux_due);
		}
		assert(l4h_timer_mux_advance(&mux, linux_due));
		assert(l4h_timer_mux_pending(&mux, L4H_TIMER_LINUX) == generation);
		assert(l4h_timer_mux_ack(&mux, L4H_TIMER_LINUX, generation));
		assert(l4h_timer_mux_next(&mux) == (foreign_due > linux_due ? foreign_due : 0));

		assert(l4h_timer_mux_advance(&mux, now + 6));
		assert(l4h_timer_mux_pending(&mux, L4H_TIMER_FOREIGN_A) == generation);
		assert(l4h_timer_mux_ack(&mux, L4H_TIMER_FOREIGN_A, generation));
		assert(!l4h_timer_mux_next(&mux));
	}
}

int main(void)
{
	test_preserve_linux_deadline();
	test_equal_deadlines();
	test_cancel_and_ack_generation();
	test_delayed_wake();
	test_clock_and_input_bounds();
	test_repeated_ordering();
	puts("L4H_TIMER_MUX_MODEL_PASS");
	return 0;
}

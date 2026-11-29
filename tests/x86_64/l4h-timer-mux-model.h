// SPDX-License-Identifier: GPL-2.0-only
#ifndef L4H_TIMER_MUX_MODEL_H
#define L4H_TIMER_MUX_MODEL_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Userspace reference model for one vCPU, with serialized operations and a
 * common, non-wrapping TSC timeline. The slots are fixed for the fixture's
 * lifetime. Each client has one generation in flight until cancel or ack.
 */
enum l4h_timer_client {
	L4H_TIMER_LINUX,
	L4H_TIMER_PROVIDER_WAIT,
	L4H_TIMER_FOREIGN_A,
	L4H_TIMER_FOREIGN_B,
	L4H_TIMER_CLIENT_COUNT,
};

enum l4h_timer_state {
	L4H_TIMER_IDLE,
	L4H_TIMER_ARMED,
	L4H_TIMER_EXPIRED,
};

enum l4h_timer_cancel_result {
	L4H_TIMER_CANCEL_REJECTED,
	L4H_TIMER_CANCELED,
	L4H_TIMER_CANCEL_EXPIRED,
};

struct l4h_timer_slot {
	enum l4h_timer_state state;
	uint64_t deadline;
	uint64_t generation; /* Retain the last accepted generation after drain. */
};

struct l4h_timer_mux {
	uint64_t now;
	struct l4h_timer_slot slots[L4H_TIMER_CLIENT_COUNT];
};

/* A stale badge can wake the provider. Only the sampled TSC makes timers due. */
static inline bool l4h_timer_mux_advance(struct l4h_timer_mux *mux,
					 uint64_t now)
{
	unsigned int client;

	if (now < mux->now)
		return false;
	mux->now = now;
	for (client = 0; client < L4H_TIMER_CLIENT_COUNT; client++) {
		struct l4h_timer_slot *slot = &mux->slots[client];

		if (slot->state == L4H_TIMER_ARMED && slot->deadline <= now)
			slot->state = L4H_TIMER_EXPIRED;
	}
	return true;
}

/*
 * A retry of the same active generation and deadline is idempotent. A new
 * generation needs an idle slot and must be greater than the last one.
 */
static inline bool l4h_timer_mux_arm(struct l4h_timer_mux *mux,
				    unsigned int client,
				    uint64_t deadline, uint64_t generation,
				    uint64_t now)
{
	struct l4h_timer_slot *slot;

	if (client >= L4H_TIMER_CLIENT_COUNT || !l4h_timer_mux_advance(mux, now))
		return false;
	slot = &mux->slots[client];
	if (slot->state != L4H_TIMER_IDLE)
		return generation == slot->generation && deadline == slot->deadline;
	if (generation <= slot->generation)
		return false;

	slot->generation = generation;
	slot->deadline = deadline;
	slot->state = deadline <= now ? L4H_TIMER_EXPIRED : L4H_TIMER_ARMED;
	return true;
}

/* A cancellation at the deadline owes the expiry even before any wake. */
static inline enum l4h_timer_cancel_result
l4h_timer_mux_cancel(struct l4h_timer_mux *mux, unsigned int client,
		     uint64_t generation, uint64_t now)
{
	struct l4h_timer_slot *slot;

	if (client >= L4H_TIMER_CLIENT_COUNT || !l4h_timer_mux_advance(mux, now))
		return L4H_TIMER_CANCEL_REJECTED;
	slot = &mux->slots[client];
	if (slot->state == L4H_TIMER_IDLE || generation != slot->generation)
		return L4H_TIMER_CANCEL_REJECTED;
	if (slot->state == L4H_TIMER_EXPIRED)
		return L4H_TIMER_CANCEL_EXPIRED;
	slot->state = L4H_TIMER_IDLE;
	return L4H_TIMER_CANCELED;
}

/* Zero means this client has no expiry awaiting acknowledgement. */
static inline uint64_t l4h_timer_mux_pending(const struct l4h_timer_mux *mux,
					     unsigned int client)
{
	if (client >= L4H_TIMER_CLIENT_COUNT ||
	    mux->slots[client].state != L4H_TIMER_EXPIRED)
		return 0;
	return mux->slots[client].generation;
}

static inline bool l4h_timer_mux_ack(struct l4h_timer_mux *mux,
				    unsigned int client, uint64_t generation)
{
	if (!generation || l4h_timer_mux_pending(mux, client) != generation)
		return false;
	mux->slots[client].state = L4H_TIMER_IDLE;
	return true;
}

/* Zero means the modeled hardware timer can be disarmed. */
static inline uint64_t l4h_timer_mux_next(const struct l4h_timer_mux *mux)
{
	uint64_t earliest = 0;
	unsigned int client;

	for (client = 0; client < L4H_TIMER_CLIENT_COUNT; client++) {
		const struct l4h_timer_slot *slot = &mux->slots[client];

		if (slot->state == L4H_TIMER_ARMED &&
		    (!earliest || slot->deadline < earliest))
			earliest = slot->deadline;
	}
	return earliest;
}

#endif

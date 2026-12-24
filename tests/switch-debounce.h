/* SPDX-License-Identifier: MIT */
#ifndef SWITCH_DEBOUNCE_H
#define SWITCH_DEBOUNCE_H

#include <stdint.h>

struct switch_debounce {
	uint8_t stable;
	uint8_t pending;
};

struct switch_event {
	uint8_t changed;
	uint8_t transient;
};

static inline struct switch_event switch_debounce_sample(struct switch_debounce *state,
							 uint8_t sample)
{
	uint8_t different = sample ^ state->stable;
	struct switch_event event = {
		.changed = state->pending & different,
		.transient = state->pending & ~different,
	};

	/* Confirm each bit only after two consecutive samples disagree with it. */
	state->stable ^= event.changed;
	state->pending = different & ~event.changed;
	return event;
}

#endif

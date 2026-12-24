// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>

#include "switch-debounce.h"

int main(void)
{
	static const struct {
		uint8_t sample, stable, changed, transient;
	} cases[] = {
		{ 0x81, 0x80, 0x00, 0x00 },
		{ 0x83, 0x81, 0x01, 0x00 },
		{ 0x85, 0x81, 0x00, 0x02 },
		{ 0x84, 0x85, 0x04, 0x00 },
		{ 0x84, 0x84, 0x01, 0x00 },
		{ 0x04, 0x84, 0x00, 0x00 },
		{ 0x84, 0x84, 0x00, 0x80 },
		{ 0x84, 0x84, 0x00, 0x00 },
	};
	struct switch_debounce state = { .stable = 0x80 };
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		struct switch_event event = switch_debounce_sample(&state, cases[i].sample);

		if (state.stable != cases[i].stable ||
		    event.changed != cases[i].changed ||
		    event.transient != cases[i].transient) {
			fprintf(stderr, "sample %zu: got stable=%02x changed=%02x transient=%02x; "
				"expected %02x/%02x/%02x\n", i + 1, (unsigned int)state.stable,
				(unsigned int)event.changed, (unsigned int)event.transient,
				(unsigned int)cases[i].stable, (unsigned int)cases[i].changed,
				(unsigned int)cases[i].transient);
			return EXIT_FAILURE;
		}
	}
	puts("PASS: switch debounce, independent bits, and transient detection");
	return EXIT_SUCCESS;
}

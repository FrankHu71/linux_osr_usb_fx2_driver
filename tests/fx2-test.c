// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "osrfx2_ioctl.h"
#include "switch-debounce.h"

#define PACKET_SIZE 64
#define DEFAULT_ITERATIONS 100
#define MAX_ITERATIONS 1000000
#define DEFAULT_POLL_MS 20
#define MAX_POLL_MS 1000

struct led_display {
	const char *name;
	unsigned long get_request;
	unsigned long set_request;
	__u8 saved;
	bool touched;
};

static volatile sig_atomic_t stop_signal;

static int parse_number(const char *text, unsigned long max, unsigned long *value)
{
	int base = (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) ? 16 : 10;
	char *end;

	if (*text < '0' || *text > '9')
		return -1;

	errno = 0;
	*value = strtoul(text, &end, base);
	return errno || *end || *value > max ? -1 : 0;
}

static int loopback(int fd, unsigned long iterations)
{
	unsigned char sent[PACKET_SIZE], received[PACKET_SIZE];
	unsigned long i;
	size_t j;
	ssize_t n;

	for (i = 0; i < iterations; ++i) {
		for (j = 0; j < sizeof(sent); ++j)
			sent[j] = (unsigned char)(i + 17 * j);

		do {
			n = write(fd, sent, sizeof(sent));
		} while (n < 0 && errno == EINTR);
		if (n < 0) {
			perror("bulk write");
			return EXIT_FAILURE;
		}
		if (n != (ssize_t)sizeof(sent)) {
			fprintf(stderr, "Iteration %lu: short write (%zd bytes)\n", i + 1, n);
			return EXIT_FAILURE;
		}

		do {
			n = read(fd, received, sizeof(received));
		} while (n < 0 && errno == EINTR);
		if (n < 0) {
			perror("bulk read");
			return EXIT_FAILURE;
		}
		if (n != (ssize_t)sizeof(received) || memcmp(sent, received, sizeof(sent))) {
			fprintf(stderr, "Iteration %lu: loopback mismatch (%zd bytes received)\n",
				i + 1, n);
			return EXIT_FAILURE;
		}
	}

	printf("PASS: %lu loopbacks of %d bytes matched\n", iterations, PACKET_SIZE);
	return EXIT_SUCCESS;
}

static void handle_stop(int sig)
{
	stop_signal = sig;
}

static bool install_stop_handlers(const char *context)
{
	struct sigaction action = { .sa_handler = handle_stop };

	sigemptyset(&action.sa_mask);
	if (sigaction(SIGINT, &action, NULL) < 0 ||
	    sigaction(SIGTERM, &action, NULL) < 0 ||
	    sigaction(SIGPIPE, &action, NULL) < 0) {
		perror(context);
		return false;
	}
	return true;
}

static bool wait_ms(unsigned long ms, const char *context)
{
	struct timespec delay = {
		.tv_sec = (time_t)(ms / 1000),
		.tv_nsec = (long)(ms % 1000) * 1000000L,
	};

	while (!stop_signal) {
		if (nanosleep(&delay, &delay) == 0)
			return !stop_signal;
		if (errno != EINTR) {
			perror(context);
			return false;
		}
	}
	return false;
}

static bool sample_switches(int fd, uint8_t *mask)
{
	int ret;

	do {
		ret = ioctl(fd, OSRFX2_GET_SWITCHES, mask);
	} while (ret < 0 && errno == EINTR && !stop_signal);

	if (stop_signal)
		return false;
	if (ret < 0)
		perror("watch-switches: read");
	return ret >= 0;
}

static bool print_switch_event(const struct timespec *start, uint8_t mask,
			       struct switch_event event)
{
	struct timespec now;
	long long seconds;
	long nanoseconds;

	if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
		perror("watch-switches: clock");
		return false;
	}
	seconds = (long long)now.tv_sec - start->tv_sec;
	nanoseconds = now.tv_nsec - start->tv_nsec;
	if (nanoseconds < 0) {
		--seconds;
		nanoseconds += 1000000000L;
	}

	if (printf("+%lld.%03ld switches: 0x%02x changed=0x%02x set=0x%02x "
		   "cleared=0x%02x transient=0x%02x\n",
		   seconds, nanoseconds / 1000000L, (unsigned int)mask,
		   (unsigned int)event.changed, (unsigned int)(event.changed & mask),
		   (unsigned int)(event.changed & ~mask),
		   (unsigned int)event.transient) < 0 || fflush(stdout) == EOF) {
		perror("watch-switches: output");
		return false;
	}
	return true;
}

static int watch_switches(int fd, unsigned long poll_ms)
{
	struct switch_debounce state = { 0 };
	struct timespec start;

	if (!install_stop_handlers("watch-switches: sigaction"))
		return EXIT_FAILURE;
	if (!sample_switches(fd, &state.stable))
		goto stopped;
	if (clock_gettime(CLOCK_MONOTONIC, &start) < 0) {
		perror("watch-switches: clock");
		return EXIT_FAILURE;
	}
	if (printf("+0.000 switches: 0x%02x (initial)\n", (unsigned int)state.stable) < 0 ||
	    fflush(stdout) == EOF) {
		perror("watch-switches: output");
		return EXIT_FAILURE;
	}

	while (wait_ms(poll_ms, "watch-switches: pause")) {
		struct switch_event event;
		uint8_t sample;

		if (!sample_switches(fd, &sample))
			break;
		event = switch_debounce_sample(&state, sample);
		if ((event.changed || event.transient) &&
		    !print_switch_event(&start, state.stable, event))
			return EXIT_FAILURE;
	}

stopped:
	return stop_signal == SIGINT || stop_signal == SIGTERM ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool led_ioctl(int fd, const struct led_display *display,
		      unsigned long request, const char *operation, __u8 *value)
{
	int ret;

	do {
		ret = ioctl(fd, request, value);
	} while (ret < 0 && errno == EINTR);
	if (ret < 0)
		fprintf(stderr, "%s: %s: %s\n", display->name, operation, strerror(errno));
	return ret >= 0;
}

static bool led_write_check(int fd, const struct led_display *display, __u8 mask)
{
	__u8 value = mask;

	if (!led_ioctl(fd, display, display->set_request, "write", &value) ||
	    !led_ioctl(fd, display, display->get_request, "readback", &value))
		return false;
	if (value != mask) {
		fprintf(stderr, "%s: expected 0x%02x, read 0x%02x\n", display->name,
			(unsigned int)mask, (unsigned int)value);
		return false;
	}
	return true;
}

static int led_test(int fd)
{
	struct led_display displays[] = {
		{ .name = "bargraph", .get_request = OSRFX2_GET_BARGRAPH,
		  .set_request = OSRFX2_SET_BARGRAPH },
		{ .name = "seven-segment", .get_request = OSRFX2_GET_SEVEN_SEG,
		  .set_request = OSRFX2_SET_SEVEN_SEG },
	};
	static const __u8 patterns[] = { 0x00, 0x55, 0xaa, 0xff };
	const size_t display_count = sizeof(displays) / sizeof(displays[0]);
	const size_t pattern_count = sizeof(patterns) / sizeof(patterns[0]);
	int result = EXIT_FAILURE;
	size_t i, j;

	if (!install_stop_handlers("led-test: sigaction"))
		return EXIT_FAILURE;

	for (j = 0; j < display_count; ++j) {
		if (stop_signal || !led_ioctl(fd, &displays[j], displays[j].get_request,
					      "save mask", &displays[j].saved))
			goto restore;
	}

	for (i = 0; i < pattern_count; ++i) {
		for (j = 0; j < display_count; ++j) {
			if (stop_signal)
				goto restore;
			/* A failed write can still have reached the board. */
			displays[j].touched = true;
			if (!led_write_check(fd, &displays[j], patterns[i]))
				goto restore;
		}
		printf("bargraph and seven-segment: 0x%02x matched\n", (unsigned int)patterns[i]);
		fflush(stdout);
		if (!wait_ms(500, "led-test: pause"))
			goto restore;
	}
	result = EXIT_SUCCESS;

restore:
	for (j = 0; j < display_count; ++j) {
		if (displays[j].touched && !led_write_check(fd, &displays[j], displays[j].saved)) {
			fprintf(stderr, "%s: could not restore mask 0x%02x\n", displays[j].name,
				(unsigned int)displays[j].saved);
			result = EXIT_FAILURE;
		}
	}
	if (stop_signal) {
		fprintf(stderr, "led-test: interrupted by signal %d\n", (int)stop_signal);
		result = EXIT_FAILURE;
	}
	if (result == EXIT_SUCCESS)
		puts("PASS: LED patterns matched on both displays; original masks restored");
	return result;
}

static void usage(const char *program)
{
	fprintf(stderr, "Usage:\n"
		"  %s DEVICE loopback [ITERATIONS]\n"
		"  %s DEVICE switches\n"
		"  %s DEVICE watch-switches [POLL_MS]\n"
		"  %s DEVICE bargraph [MASK]\n"
		"  %s DEVICE seven-segment [MASK]\n"
		"  %s DEVICE led-test\n",
		program, program, program, program, program, program);
}

int main(int argc, char **argv)
{
	unsigned long request = 0, number = DEFAULT_ITERATIONS;
	int fd, result, mode = O_RDONLY;
	const char *command;
	bool set_led, test_leds = false, watch = false;
	__u8 value;

	if (argc == 2 && !strcmp(argv[1], "--help")) {
		usage(argv[0]);
		return EXIT_SUCCESS;
	}
	if (argc < 3 || argc > 4)
		goto invalid;

	command = argv[2];
	set_led = argc == 4;
	if (!strcmp(command, "loopback")) {
		mode = O_RDWR;
		if (argc == 4 && (parse_number(argv[3], MAX_ITERATIONS, &number) || !number))
			goto invalid;
	} else if (!strcmp(command, "switches") && argc == 3) {
		request = OSRFX2_GET_SWITCHES;
	} else if (!strcmp(command, "watch-switches")) {
		watch = true;
		number = DEFAULT_POLL_MS;
		if (argc == 4 && (parse_number(argv[3], MAX_POLL_MS, &number) || !number))
			goto invalid;
	} else if (!strcmp(command, "bargraph")) {
		request = set_led ? OSRFX2_SET_BARGRAPH : OSRFX2_GET_BARGRAPH;
	} else if (!strcmp(command, "seven-segment")) {
		request = set_led ? OSRFX2_SET_SEVEN_SEG : OSRFX2_GET_SEVEN_SEG;
	} else if (!strcmp(command, "led-test") && argc == 3) {
		test_leds = true;
		mode = O_RDWR;
	} else {
		goto invalid;
	}

	if (request && set_led) {
		if (parse_number(argv[3], 255, &number))
			goto invalid;
		mode = O_WRONLY;
	}

	fd = open(argv[1], mode);
	if (fd < 0) {
		perror(argv[1]);
		return EXIT_FAILURE;
	}

	if (watch) {
		result = watch_switches(fd, number);
	} else if (test_leds) {
		result = led_test(fd);
	} else if (!request) {
		result = loopback(fd, number);
	} else {
		value = (__u8)number;
		if (ioctl(fd, request, &value) < 0) {
			perror(command);
			result = EXIT_FAILURE;
		} else {
			printf("%s: 0x%02x\n", command, (unsigned int)value);
			result = EXIT_SUCCESS;
		}
	}
	close(fd);
	return result;

invalid:
	usage(argv[0]);
	return EXIT_FAILURE;
}

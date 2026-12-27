// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#include "fx2-doctor.h"
#include "osrfx2_ioctl.h"
#include "switch-debounce.h"

#define PACKET_SIZE 64
#define DEFAULT_ITERATIONS 100
#define MAX_ITERATIONS 1000000
#define MAX_ENDURANCE_SECONDS 3600
#define DEFAULT_POLL_MS 20
#define MAX_POLL_MS 1000
#define DEFAULT_RECONNECT_SECONDS 30
#define MAX_RECONNECT_SECONDS 300
#define RECONNECT_POLL_MS 100
#define RECONNECT_ITERATIONS 5
#define LED_POSITIONS 8

struct led_display {
	const char *name;
	unsigned long get_request;
	unsigned long set_request;
	__u8 saved;
	bool touched;
};

static volatile sig_atomic_t stop_signal;

enum packet_result {
	PACKET_OK,
	PACKET_IO,
	PACKET_SHORT_WRITE,
	PACKET_SHORT_READ,
	PACKET_MISMATCH,
	PACKET_INTERRUPTED,
};

struct packet_status {
	enum packet_result result;
	const char *operation;
	ssize_t size;
	int error;
};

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

static struct packet_status exchange_packet(int fd, unsigned long iteration, bool interruptible)
{
	unsigned char sent[PACKET_SIZE], received[PACKET_SIZE];
	size_t j;
	ssize_t n;

	for (j = 0; j < sizeof(sent); ++j)
		sent[j] = (unsigned char)(iteration + 17 * j);

	do {
		if (interruptible && stop_signal)
			return (struct packet_status){ .result = PACKET_INTERRUPTED };
		n = write(fd, sent, sizeof(sent));
	} while (n < 0 && errno == EINTR);
	if (n < 0)
		return (struct packet_status){ PACKET_IO, "bulk write", 0, errno };
	if (n != (ssize_t)sizeof(sent))
		return (struct packet_status){ PACKET_SHORT_WRITE, "bulk write", n, 0 };

	/* Once sent, drain the reply even when the operator requests a stop. */
	do {
		n = read(fd, received, sizeof(received));
	} while (n < 0 && errno == EINTR);
	if (n < 0)
		return (struct packet_status){ PACKET_IO, "bulk read", 0, errno };
	if (n != (ssize_t)sizeof(received))
		return (struct packet_status){ PACKET_SHORT_READ, "bulk read", n, 0 };
	if (memcmp(sent, received, sizeof(sent)))
		return (struct packet_status){ PACKET_MISMATCH, "bulk read", n, 0 };
	return (struct packet_status){ .result = PACKET_OK };
}

static int loopback(int fd, unsigned long iterations)
{
	unsigned long i;

	for (i = 0; i < iterations; ++i) {
		struct packet_status status = exchange_packet(fd, i, false);

		switch (status.result) {
		case PACKET_OK:
			break;
		case PACKET_IO:
			fprintf(stderr, "%s: %s\n", status.operation, strerror(status.error));
			return EXIT_FAILURE;
		case PACKET_SHORT_WRITE:
			fprintf(stderr, "Iteration %lu: short write (%zd bytes)\n",
				i + 1, status.size);
			return EXIT_FAILURE;
		case PACKET_SHORT_READ:
		case PACKET_MISMATCH:
			fprintf(stderr, "Iteration %lu: loopback mismatch (%zd bytes received)\n",
				i + 1, status.size);
			return EXIT_FAILURE;
		case PACKET_INTERRUPTED:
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

static double elapsed_seconds(const struct timespec *start, const struct timespec *end)
{
	return (double)(end->tv_sec - start->tv_sec) +
		(double)(end->tv_nsec - start->tv_nsec) / 1000000000.0;
}

static int loopback_endurance(int fd, unsigned long seconds)
{
	struct timespec start, before, after;
	double latency_sum = 0, latency_min = 0, latency_max = 0, elapsed;
	unsigned long completed = 0;
	unsigned int timeouts = 0, short_writes = 0, short_reads = 0;
	unsigned int mismatches = 0, io_errors = 0;
	bool failed = false;

	if (!install_stop_handlers("loopback-endurance: sigaction"))
		return EXIT_FAILURE;
	if (clock_gettime(CLOCK_MONOTONIC, &start) < 0)
		goto clock_error;

	while (!stop_signal) {
		struct packet_status status;
		double latency;

		if (clock_gettime(CLOCK_MONOTONIC, &before) < 0)
			goto clock_error;
		if (elapsed_seconds(&start, &before) >= (double)seconds)
			break;
		status = exchange_packet(fd, completed, true);
		if (status.result == PACKET_INTERRUPTED)
			break;
		switch (status.result) {
		case PACKET_OK:
			if (clock_gettime(CLOCK_MONOTONIC, &after) < 0)
				goto clock_error;
			latency = elapsed_seconds(&before, &after);
			if (!completed || latency < latency_min)
				latency_min = latency;
			if (latency > latency_max)
				latency_max = latency;
			latency_sum += latency;
			++completed;
			continue;
		case PACKET_IO:
			if (status.error == ETIMEDOUT || status.error == ETIME)
				++timeouts;
			else
				++io_errors;
			fprintf(stderr, "Transfer %lu: %s: %s\n", completed + 1,
				status.operation, strerror(status.error));
			break;
		case PACKET_SHORT_WRITE:
			++short_writes;
			fprintf(stderr, "Transfer %lu: short write (%zd bytes)\n",
				completed + 1, status.size);
			break;
		case PACKET_SHORT_READ:
			++short_reads;
			fprintf(stderr, "Transfer %lu: short read (%zd bytes)\n",
				completed + 1, status.size);
			break;
		case PACKET_MISMATCH:
			++mismatches;
			fprintf(stderr, "Transfer %lu: payload mismatch\n", completed + 1);
			break;
		case PACKET_INTERRUPTED:
			break;
		}
		failed = true;
		break;
	}
	if (clock_gettime(CLOCK_MONOTONIC, &after) < 0)
		goto clock_error;
	elapsed = elapsed_seconds(&start, &after);
	printf("%s: %lu completed round trips in %.3f s, %llu bytes each direction, "
	       "%.2f KiB/s each direction\n",
	       failed ? "FAIL" : stop_signal ? "INTERRUPTED" : "PASS",
	       completed, elapsed, (unsigned long long)completed * PACKET_SIZE,
	       elapsed > 0 ? (double)completed * PACKET_SIZE / (1024.0 * elapsed) : 0.0);
	if (completed)
		printf("Round-trip latency (min/mean/max): %.3f / %.3f / %.3f ms\n",
		       latency_min * 1000.0, latency_sum * 1000.0 / (double)completed,
		       latency_max * 1000.0);
	else
		puts("Round-trip latency: unavailable (no verified transfers)");
	printf("Errors: timeouts=%u short_writes=%u short_reads=%u mismatches=%u io=%u\n",
	       timeouts, short_writes, short_reads, mismatches, io_errors);
	if (fflush(stdout) == EOF && !stop_signal)
		return EXIT_FAILURE;
	return failed ? EXIT_FAILURE : stop_signal ? 128 + stop_signal : EXIT_SUCCESS;

clock_error:
	perror("loopback-endurance: clock");
	return EXIT_FAILURE;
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

static char *device_interface(int fd)
{
	char path[PATH_MAX];
	struct stat st;

	if (fstat(fd, &st) < 0)
		return NULL;
	if (!S_ISCHR(st.st_mode)) {
		errno = ENOTTY;
		return NULL;
	}
	snprintf(path, sizeof(path), "/sys/dev/char/%u:%u/device",
		 major(st.st_rdev), minor(st.st_rdev));
	return realpath(path, NULL);
}

static int reopen_at_interface(const char *interface, char *node, size_t capacity)
{
	glob_t devices = { 0 };
	int fd = -1, error = ENOENT;
	size_t i;

	glob("/sys/class/misc/osrfx2[0-9]*/device", GLOB_NOSORT, NULL, &devices);
	for (i = 0; i < devices.gl_pathc; ++i) {
		const char *link = devices.gl_pathv[i];
		const char *name = link + sizeof("/sys/class/misc/") - 1;
		char *target = realpath(link, NULL);
		bool match = target && strcmp(target, interface) == 0;

		free(target);
		if (!match)
			continue;
		if (snprintf(node, capacity, "/dev/%.*s", (int)strcspn(name, "/"), name) >=
		    (int)capacity)
			continue;
		fd = open(node, O_RDWR | O_CLOEXEC);
		if (fd < 0) {
			error = errno;
			continue;
		}
		target = device_interface(fd);
		match = target && strcmp(target, interface) == 0;
		free(target);
		if (match)
			break;
		close(fd);
		fd = -1;
		error = ENODEV;
	}
	globfree(&devices);
	errno = error;
	return fd;
}

static bool within_reconnect_wait(const struct timespec *start, unsigned long seconds,
				  const char *stage)
{
	struct timespec now;

	if (stop_signal)
		fprintf(stderr, "reconnect: interrupted while waiting for %s.\n", stage);
	else if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
		perror("reconnect: clock");
	else if (elapsed_seconds(start, &now) >= (double)seconds)
		fprintf(stderr, "reconnect: timed out waiting for %s.\n", stage);
	else
		return true;
	return false;
}

static int reconnect(int fd, const char *original, unsigned long seconds)
{
	struct timespec start;
	char node[PATH_MAX], *interface = NULL;
	int result = EXIT_FAILURE, error = ENOENT;
	bool disconnected = false;
	__u8 value;

	if (!install_stop_handlers("reconnect: sigaction"))
		goto done;
	interface = device_interface(fd);
	if (!interface || ioctl(fd, OSRFX2_GET_SWITCHES, &value) < 0) {
		perror("reconnect: identify the initial FX2");
		goto done;
	}
	printf("Unplug %s or detach it via USB/IP (timeout: %lu s).\n", original, seconds);
	if (fflush(stdout) == EOF)
		goto done;
	if (clock_gettime(CLOCK_MONOTONIC, &start) < 0)
		goto clock_error;
	while (within_reconnect_wait(&start, seconds, "disconnect on the old handle")) {
		if (ioctl(fd, OSRFX2_GET_SWITCHES, &value) < 0) {
			error = errno;
			if (error == ENODEV) {
				disconnected = true;
				break;
			}
			if (error != EINTR && error != ESHUTDOWN && error != EPROTO &&
			    error != ETIMEDOUT) {
				fprintf(stderr, "reconnect: old handle returned an unexpected error: %s\n",
					strerror(error));
				goto done;
			}
		}
		wait_ms(RECONNECT_POLL_MS, "reconnect: disconnect wait");
	}
	if (!disconnected)
		goto done;
	if (close(fd) < 0) {
		fd = -1;
		perror("reconnect: close the old handle");
		goto done;
	}
	fd = -1;
	puts("Old handle returned ENODEV and was closed.");
	printf("Reconnect the same board to the same USB port, or reattach it via USB/IP "
	       "to the same virtual port (timeout: %lu s).\n", seconds);
	if (fflush(stdout) == EOF)
		goto done;
	if (clock_gettime(CLOCK_MONOTONIC, &start) < 0)
		goto clock_error;
	while (within_reconnect_wait(&start, seconds, "the FX2 to reconnect")) {
		fd = reopen_at_interface(interface, node, sizeof(node));
		if (fd >= 0)
			break;
		error = errno;
		wait_ms(RECONNECT_POLL_MS, "reconnect: reattach wait");
	}
	if (fd < 0) {
		if (!stop_signal)
			fprintf(stderr, "reconnect: last node-open result: %s\n", strerror(error));
		goto done;
	}
	printf("Reopened the FX2 as %s; checking bulk loopback.\n", node);
	if (fflush(stdout) == EOF)
		goto done;
	if (!stop_signal)
		result = loopback(fd, RECONNECT_ITERATIONS);
	if (result != EXIT_SUCCESS && !stop_signal)
		fputs("reconnect: bulk verification after reconnect failed.\n", stderr);
	goto done;

clock_error:
	perror("reconnect: clock");
done:
	if (fd >= 0)
		close(fd);
	free(interface);
	return stop_signal ? 128 + stop_signal : result;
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

static int watch_switch_events(int fd)
{
	struct pollfd event = { .fd = fd, .events = POLLPRI };
	sigset_t signals, previous;
	int result = EXIT_FAILURE;

	if (!install_stop_handlers("watch-switch-events: sigaction"))
		return EXIT_FAILURE;
	sigemptyset(&signals);
	sigaddset(&signals, SIGINT);
	sigaddset(&signals, SIGTERM);
	if (sigprocmask(SIG_BLOCK, &signals, &previous) < 0) {
		perror("watch-switch-events: block signals");
		return EXIT_FAILURE;
	}
	puts("Waiting for interrupt-driven switch changes (Ctrl+C to stop).");
	if (fflush(stdout) == EOF)
		goto done;
	while (!stop_signal) {
		__u8 mask;

		if (ppoll(&event, 1, NULL, &previous) < 0) {
			if (errno == EINTR)
				continue;
			perror("watch-switch-events: wait");
			break;
		}
		if (ioctl(fd, OSRFX2_WAIT_SWITCH_EVENT, &mask) < 0) {
			if (errno == EAGAIN || errno == EINTR)
				continue;
			if (errno == ENODEV)
				fputs("watch-switch-events: FX2 disconnected.\n", stderr);
			else
				perror("watch-switch-events: read event");
			break;
		}
		if (printf("switch event: 0x%02x\n", (unsigned int)mask) < 0 || fflush(stdout) == EOF)
			break;
	}
	if (stop_signal == SIGINT || stop_signal == SIGTERM)
		result = EXIT_SUCCESS;
done:
	if (sigprocmask(SIG_SETMASK, &previous, NULL) < 0) {
		perror("watch-switch-events: restore signal mask");
		return EXIT_FAILURE;
	}
	return result;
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

static bool led_apply(int fd, struct led_display *display, __u8 mask)
{
	if (stop_signal)
		return false;
	/* A failed write can still have reached the board. */
	display->touched = true;
	return led_write_check(fd, display, mask);
}

static int led_patterns(int fd, struct led_display *displays, size_t count)
{
	static const __u8 patterns[] = { 0x00, 0x55, 0xaa, 0xff };
	size_t i, j;

	for (i = 0; i < sizeof(patterns) / sizeof(patterns[0]); ++i) {
		for (j = 0; j < count; ++j) {
			if (!led_apply(fd, &displays[j], patterns[i]))
				return EXIT_FAILURE;
		}
		printf("bargraph and seven-segment: 0x%02x matched\n", (unsigned int)patterns[i]);
		fflush(stdout);
		if (!wait_ms(500, "led-test: pause"))
			return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}

enum led_answer {
	LED_STOP,
	LED_LIT,
	LED_VISUAL_FAILURE,
};

static int led_walk_read(char *ch)
{
	struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };

	while (!stop_signal) {
		/* Bound the wait in case a signal arrives just before poll(). */
		int ready = poll(&input, 1, 100);
		ssize_t n;

		if (ready == 0 || (ready < 0 && errno == EINTR))
			continue;
		if (ready < 0) {
			perror("led-walk: poll");
			return -1;
		}
		if (stop_signal)
			break;
		n = read(STDIN_FILENO, ch, 1);
		if (n >= 0)
			return (int)n;
		if (errno != EINTR) {
			perror("led-walk: input");
			return -1;
		}
	}
	return -1;
}

static enum led_answer led_walk_prompt(const struct led_display *display,
				       unsigned int position, unsigned int mask)
{
	while (!stop_signal) {
		bool extra = false;
		int answer = -1, n;
		char ch;

		if (printf("%s position %u (mask 0x%02x): is only the expected light on? [y/n/q] ",
			   display->name, position, mask) < 0 || fflush(stdout) == EOF) {
			perror("led-walk: prompt");
			break;
		}
		while ((n = led_walk_read(&ch)) > 0 && ch != '\n') {
			if (ch == ' ' || ch == '\t' || ch == '\r')
				continue;
			if (answer >= 0)
				extra = true;
			else
				answer = (unsigned char)ch;
		}
		if (n < 0 || stop_signal)
			break;
		if (n == 0) {
			fputs("led-walk: input closed; test incomplete\n", stderr);
			break;
		}
		if (!extra) {
			if (answer == 'y' || answer == 'Y')
				return LED_LIT;
			if (answer == 'n' || answer == 'N')
				return LED_VISUAL_FAILURE;
			if (answer == 'q' || answer == 'Q') {
				fputs("led-walk: stopped by operator; test incomplete\n", stderr);
				break;
			}
		}
		fputs("led-walk: enter y, n, or q\n", stderr);
	}
	return LED_STOP;
}

static int led_walk(int fd, struct led_display *displays, size_t count)
{
	unsigned int position, failures = 0;
	size_t j;

	for (j = 0; j < count; ++j) {
		if (!led_apply(fd, &displays[j], 0))
			return EXIT_FAILURE;
	}

	for (j = 0; j < count; ++j) {
		for (position = 1; position <= LED_POSITIONS; ++position) {
			unsigned int mask = 1u << (position - 1);
			enum led_answer answer;

			if (!led_apply(fd, &displays[j], (__u8)mask)) {
				if (!stop_signal)
					fprintf(stderr, "led-walk: hardware check failed for %s position %u\n",
						displays[j].name, position);
				return EXIT_FAILURE;
			}
			answer = led_walk_prompt(&displays[j], position, mask);
			if (answer == LED_STOP)
				return EXIT_FAILURE;
			if (answer == LED_VISUAL_FAILURE) {
				fprintf(stderr, "led-walk: visual failure at %s position %u (mask 0x%02x)\n",
					displays[j].name, position, mask);
				++failures;
			}
		}
		if (j + 1 < count && !led_apply(fd, &displays[j], 0))
			return EXIT_FAILURE;
	}
	if (failures) {
		fprintf(stderr, "led-walk: %u visual failure(s) across %zu positions\n",
			failures, count * LED_POSITIONS);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}

static int led_test(int fd, bool guided)
{
	struct led_display displays[] = {
		{ .name = "bargraph", .get_request = OSRFX2_GET_BARGRAPH,
		  .set_request = OSRFX2_SET_BARGRAPH },
		{ .name = "seven-segment", .get_request = OSRFX2_GET_SEVEN_SEG,
		  .set_request = OSRFX2_SET_SEVEN_SEG },
	};
	const size_t display_count = sizeof(displays) / sizeof(displays[0]);
	const char *command = guided ? "led-walk" : "led-test";
	bool touched = false, restored = true;
	int result = EXIT_FAILURE;
	size_t j;

	if (!install_stop_handlers(guided ? "led-walk: sigaction" : "led-test: sigaction"))
		return EXIT_FAILURE;

	for (j = 0; j < display_count; ++j) {
		if (stop_signal || !led_ioctl(fd, &displays[j], displays[j].get_request,
					      "save mask", &displays[j].saved))
			goto restore;
	}

	result = guided ? led_walk(fd, displays, display_count) :
			  led_patterns(fd, displays, display_count);

restore:
	for (j = 0; j < display_count; ++j) {
		if (!displays[j].touched)
			continue;
		touched = true;
		if (!led_write_check(fd, &displays[j], displays[j].saved)) {
			fprintf(stderr, "%s: could not restore mask 0x%02x\n", displays[j].name,
				(unsigned int)displays[j].saved);
			restored = false;
			result = EXIT_FAILURE;
		}
	}
	if (stop_signal) {
		fprintf(stderr, "%s: interrupted by signal %d\n", command, (int)stop_signal);
		result = EXIT_FAILURE;
	}
	if (result == EXIT_SUCCESS)
		puts(guided ? "PASS: operator confirmed every LED position; original masks restored" :
			      "PASS: LED patterns matched on both displays; original masks restored");
	else if (guided && touched && restored)
		fputs("led-walk: original masks restored\n", stderr);
	return result;
}

static void usage(const char *program)
{
	fprintf(stderr, "Usage:\n"
		"  %s doctor\n"
		"  %s DEVICE loopback [ITERATIONS]\n"
		"  %s DEVICE loopback-endurance SECONDS\n"
		"  %s DEVICE reconnect [TIMEOUT_SECONDS]\n"
		"  %s DEVICE switches\n"
		"  %s DEVICE watch-switches [POLL_MS]\n"
		"  %s DEVICE watch-switch-events\n"
		"  %s DEVICE bargraph [MASK]\n"
		"  %s DEVICE seven-segment [MASK]\n"
		"  %s DEVICE led-test\n"
		"  %s DEVICE led-walk\n",
		program, program, program, program, program, program, program, program,
		program, program, program);
}

int main(int argc, char **argv)
{
	unsigned long request = 0, number = DEFAULT_ITERATIONS;
	int fd, result, mode = O_RDONLY;
	const char *command;
	bool set_led, test_leds = false, guided = false, watch = false, endurance = false;
	bool test_reconnect = false, watch_events = false;
	__u8 value;

	if (argc == 2 && !strcmp(argv[1], "--help")) {
		usage(argv[0]);
		return EXIT_SUCCESS;
	}
	if (argc == 2 && !strcmp(argv[1], "doctor"))
		return fx2_doctor();
	if (argc < 3 || argc > 4)
		goto invalid;

	command = argv[2];
	set_led = argc == 4;
	if (!strcmp(command, "loopback")) {
		mode = O_RDWR;
		if (argc == 4 && (parse_number(argv[3], MAX_ITERATIONS, &number) || !number))
			goto invalid;
	} else if (!strcmp(command, "loopback-endurance")) {
		if (argc != 4 || parse_number(argv[3], MAX_ENDURANCE_SECONDS, &number) || !number)
			goto invalid;
		endurance = true;
		mode = O_RDWR;
	} else if (!strcmp(command, "reconnect")) {
		number = DEFAULT_RECONNECT_SECONDS;
		if (argc == 4 && (parse_number(argv[3], MAX_RECONNECT_SECONDS, &number) || !number))
			goto invalid;
		test_reconnect = true;
		mode = O_RDWR;
	} else if (!strcmp(command, "switches") && argc == 3) {
		request = OSRFX2_GET_SWITCHES;
	} else if (!strcmp(command, "watch-switches")) {
		watch = true;
		number = DEFAULT_POLL_MS;
		if (argc == 4 && (parse_number(argv[3], MAX_POLL_MS, &number) || !number))
			goto invalid;
	} else if (!strcmp(command, "watch-switch-events") && argc == 3) {
		watch_events = true;
		mode = O_RDONLY | O_NONBLOCK;
	} else if (!strcmp(command, "bargraph")) {
		request = set_led ? OSRFX2_SET_BARGRAPH : OSRFX2_GET_BARGRAPH;
	} else if (!strcmp(command, "seven-segment")) {
		request = set_led ? OSRFX2_SET_SEVEN_SEG : OSRFX2_GET_SEVEN_SEG;
	} else if (argc == 3 && (!strcmp(command, "led-test") || !strcmp(command, "led-walk"))) {
		test_leds = true;
		guided = !strcmp(command, "led-walk");
		mode = O_RDWR;
	} else {
		goto invalid;
	}

	if (request && set_led) {
		if (parse_number(argv[3], 255, &number))
			goto invalid;
		mode = O_WRONLY;
	}

	if (guided && fcntl(STDIN_FILENO, F_GETFL) < 0) {
		perror("led-walk: stdin");
		return EXIT_FAILURE;
	}

	fd = open(argv[1], mode);
	if (fd < 0) {
		perror(argv[1]);
		return EXIT_FAILURE;
	}

	if (test_reconnect) {
		return reconnect(fd, argv[1], number);
	} else if (watch_events) {
		result = watch_switch_events(fd);
	} else if (watch) {
		result = watch_switches(fd, number);
	} else if (test_leds) {
		result = led_test(fd, guided);
	} else if (endurance) {
		result = loopback_endurance(fd, number);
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

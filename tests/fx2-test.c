// SPDX-License-Identifier: MIT
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "osrfx2_ioctl.h"

#define PACKET_SIZE 64
#define DEFAULT_ITERATIONS 100
#define MAX_ITERATIONS 1000000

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

static void usage(const char *program)
{
	fprintf(stderr, "Usage:\n"
		"  %s DEVICE loopback [ITERATIONS]\n"
		"  %s DEVICE switches\n"
		"  %s DEVICE bargraph [MASK]\n"
		"  %s DEVICE seven-segment [MASK]\n",
		program, program, program, program);
}

int main(int argc, char **argv)
{
	unsigned long request = 0, number = DEFAULT_ITERATIONS;
	int fd, result, mode = O_RDONLY;
	const char *command;
	bool set_led;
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
	} else if (!strcmp(command, "bargraph")) {
		request = set_led ? OSRFX2_SET_BARGRAPH : OSRFX2_GET_BARGRAPH;
	} else if (!strcmp(command, "seven-segment")) {
		request = set_led ? OSRFX2_SET_SEVEN_SEG : OSRFX2_GET_SEVEN_SEG;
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

	if (!request) {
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

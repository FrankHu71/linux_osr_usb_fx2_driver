// SPDX-License-Identifier: MIT
#define _XOPEN_SOURCE 700

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "fx2-doctor.h"

#define USB_DEVICES "/sys/bus/usb/devices"
#define MISC_DEVICES "/sys/class/misc"

static const char *basename_of(const char *path)
{
	return strrchr(path, '/') + 1;
}

static bool matches_id(const char *path, const char *attribute, const char *expected)
{
	char filename[PATH_MAX], value[5];
	FILE *file;
	bool match;

	if (snprintf(filename, sizeof(filename), "%s/%s", path, attribute) >=
	    (int)sizeof(filename))
		return false;
	file = fopen(filename, "r");
	if (!file)
		return false;
	match = fscanf(file, "%4s", value) == 1 && strcmp(value, expected) == 0;
	fclose(file);
	return match;
}

static bool access_result(const char *node, int error)
{
	switch (error) {
	case EACCES:
	case EPERM:
		printf("    %s: permission denied; check node permissions or run with sudo.\n",
		       node);
		break;
	case EBUSY:
		printf("    %s: already open; close the other FX2 client and try again.\n",
		       node);
		break;
	case ENOENT:
	case ENODEV:
	case ENXIO:
		printf("    %s: device node missing or gone; check udev and USB attachment.\n",
		       node);
		break;
	default:
		printf("    %s: cannot open: %s.\n", node, strerror(error));
		break;
	}
	return false;
}

static bool check_node(const char *entry)
{
	char attribute[PATH_MAX], node[PATH_MAX];
	unsigned int major_id, minor_id;
	struct stat st;
	FILE *file;
	int fd, matched;

	if (snprintf(attribute, sizeof(attribute), "%s/dev", entry) >= (int)sizeof(attribute) ||
	    snprintf(node, sizeof(node), "/dev/%s", basename_of(entry)) >= (int)sizeof(node))
		return false;
	file = fopen(attribute, "r");
	if (!file)
		return access_result(node, errno);
	matched = fscanf(file, "%u:%u", &major_id, &minor_id);
	fclose(file);
	if (matched != 2) {
		printf("    %s: cannot verify kernel device number; check sysfs.\n", node);
		return false;
	}
	if (stat(node, &st) < 0)
		return access_result(node, errno);
	if (!S_ISCHR(st.st_mode) || major(st.st_rdev) != major_id || minor(st.st_rdev) != minor_id) {
		printf("    %s: not the registered FX2 node; check udev.\n", node);
		return false;
	}
	fd = open(node, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0)
		return access_result(node, errno);
	close(fd);
	printf("    %s: ready (read-only open succeeded).\n", node);
	return true;
}

static bool report_nodes(const char *interface, const glob_t *nodes)
{
	bool found = false, ready = false;
	size_t i;

	for (i = 0; i < nodes->gl_pathc; ++i) {
		const char *entry = nodes->gl_pathv[i];
		char link[PATH_MAX], *parent;

		if (snprintf(link, sizeof(link), "%s/device", entry) >= (int)sizeof(link))
			continue;
		parent = realpath(link, NULL);
		if (parent && strcmp(parent, interface) == 0) {
			found = true;
			ready |= check_node(entry);
		}
		free(parent);
	}
	if (!found)
		puts("    No registered /dev/osrfx2N node; check the kernel log and udev.");
	return ready;
}

static bool report_board(const char *board, const glob_t *nodes)
{
	char pattern[PATH_MAX], *path = realpath(board, NULL);
	glob_t interfaces = { 0 };
	const char *vhci;
	bool ready = false, bound = false;
	size_t i;

	printf("USB 0547:1002: present at %s\n", basename_of(board));
	if (!path) {
		puts("  Cannot resolve the USB device in sysfs; check lsusb -t.");
		return false;
	}
	vhci = strstr(path, "/vhci_hcd.");
	if (vhci) {
		++vhci;
		printf("  USB/IP: attached via %.*s; run sudo usbip port for remote details.\n",
		       (int)strcspn(vhci, "/"), vhci);
	} else {
		puts("  USB/IP: not detected for this device; check lsusb -t for its topology.");
	}
	if (snprintf(pattern, sizeof(pattern), "%s/*:*", path) < (int)sizeof(pattern))
		glob(pattern, GLOB_NOSORT, NULL, &interfaces);
	for (i = 0; i < interfaces.gl_pathc; ++i) {
		const char *interface = interfaces.gl_pathv[i];
		char link[PATH_MAX], *driver;

		if (snprintf(link, sizeof(link), "%s/driver", interface) >= (int)sizeof(link))
			continue;
		driver = realpath(link, NULL);
		printf("  Interface %s: %s.\n", basename_of(interface),
		       driver ? basename_of(driver) : "no driver bound");
		if (driver && strcmp(basename_of(driver), "osrfx2") == 0) {
			bound = true;
			ready |= report_nodes(interface, nodes);
		}
		free(driver);
	}
	if (!bound)
		puts("  osrfx2 is not bound; check lsusb -t, lsmod, and the kernel log.");
	globfree(&interfaces);
	free(path);
	return ready;
}

int fx2_doctor(void)
{
	glob_t usb = { 0 }, nodes = { 0 };
	bool found = false, ready = false;
	int result;
	size_t i;

	if (access(USB_DEVICES, R_OK | X_OK) < 0) {
		fprintf(stderr, "doctor: USB sysfs unavailable: %s; check lsusb and sysfs.\n",
			strerror(errno));
		return EXIT_FAILURE;
	}
	result = glob(USB_DEVICES "/*", GLOB_NOSORT, NULL, &usb);
	if (result != 0 && result != GLOB_NOMATCH) {
		globfree(&usb);
		fputs("doctor: could not enumerate USB sysfs; check lsusb.\n", stderr);
		return EXIT_FAILURE;
	}
	glob(MISC_DEVICES "/osrfx2[0-9]*", GLOB_NOSORT, NULL, &nodes);
	for (i = 0; i < usb.gl_pathc; ++i) {
		const char *path = usb.gl_pathv[i];

		if (matches_id(path, "idVendor", "0547") &&
		    matches_id(path, "idProduct", "1002")) {
			found = true;
			ready |= report_board(path, &nodes);
		}
	}
	if (!found) {
		puts("USB 0547:1002: not found.");
		puts("  Check the cable and lsusb; in a guest, check sudo usbip port and host sharing.");
	}
	globfree(&nodes);
	globfree(&usb);
	return ready ? EXIT_SUCCESS : EXIT_FAILURE;
}

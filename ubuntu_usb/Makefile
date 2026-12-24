KDIR ?= /lib/modules/$(shell uname -r)/build
CFLAGS ?= -O2

.PHONY: all module tools clean

all: module tools

module:
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" modules

tools: fx2-test

fx2-test: fx2-test.c osrfx2_ioctl.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic $(LDFLAGS) -o $@ $< $(LDLIBS)

clean:
	$(RM) fx2-test
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" clean

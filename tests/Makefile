CFLAGS ?= -O2

.PHONY: all check clean

all: fx2-test

fx2-test: fx2-test.c ../src/osrfx2_ioctl.h switch-debounce.h
	$(CC) $(CPPFLAGS) -I../src $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic $(LDFLAGS) -o $@ $< $(LDLIBS)

check: switch-debounce-test
	./switch-debounce-test

switch-debounce-test: switch-debounce-test.c switch-debounce.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic $(LDFLAGS) -o $@ $< $(LDLIBS)

clean:
	$(RM) fx2-test switch-debounce-test

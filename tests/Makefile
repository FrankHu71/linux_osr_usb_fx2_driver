CFLAGS ?= -O2

.PHONY: all clean

all: fx2-test

fx2-test: fx2-test.c ../src/osrfx2_ioctl.h
	$(CC) $(CPPFLAGS) -I../src $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic $(LDFLAGS) -o $@ $< $(LDLIBS)

clean:
	$(RM) fx2-test

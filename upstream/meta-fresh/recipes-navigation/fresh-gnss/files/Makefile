# SPDX-License-Identifier: GPL-2.0-or-later
CFLAGS ?= -O2 -g
override CFLAGS += -std=gnu11 -Wall -Wextra
PKG_CONFIG ?= pkg-config
GIO = gio-2.0 gio-unix-2.0

all: fresh-gnss gnss-test fresh-gnss-off

fresh-gnss: fresh-gnss.c gnss-hal.c gnss-fsm.c gnss-aid.c nmea.c
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags $(GIO) libgbinder) $(LDFLAGS) -o $@ $^ $(shell $(PKG_CONFIG) --libs $(GIO) libgbinder) -lm

gnss-test: gnss-test.c nmea.c
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags $(GIO)) $(LDFLAGS) -o $@ $^ $(shell $(PKG_CONFIG) --libs $(GIO)) -lm

fresh-gnss-off: fresh-gnss-off.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

tests/test-core: tests/test-core.c gnss-fsm.c gnss-aid.c nmea.c
	$(CC) $(CFLAGS) -I. $(LDFLAGS) -o $@ $^ -lm

check: tests/test-core
	./tests/test-core

clean:
	rm -f fresh-gnss gnss-test fresh-gnss-off tests/test-core

.PHONY: all check clean

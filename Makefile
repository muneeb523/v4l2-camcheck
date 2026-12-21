# SPDX-License-Identifier: MIT
#
# make            build camcheck
# make test       build and run the unit tests (host only, no camera needed)
# make install    install to $(DESTDIR)$(PREFIX)/bin
#
# Cross builds and Yocto pass CC, CFLAGS and LDFLAGS in the environment.

CC ?= cc
CFLAGS ?= -O2 -g
WARN := -std=gnu11 -Wall -Wextra -Wshadow -Wformat=2 -Wstrict-prototypes
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin

SRC := src/camcheck.c src/rawstats.c
HDR := src/rawstats.h

all: camcheck

camcheck: $(SRC) $(HDR)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $(SRC)

tests/test_rawstats: tests/test_rawstats.c src/rawstats.c $(HDR)
	$(CC) $(WARN) $(CFLAGS) -Isrc $(LDFLAGS) -o $@ tests/test_rawstats.c src/rawstats.c -lm

test: tests/test_rawstats
	./tests/test_rawstats

install: camcheck
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 camcheck $(DESTDIR)$(BINDIR)/camcheck

clean:
	rm -f camcheck tests/test_rawstats

.PHONY: all test install clean

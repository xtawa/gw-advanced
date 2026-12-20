# SPDX-License-Identifier: GPL-2.0-or-later
CFLAGS ?= -O2 -g
override CFLAGS += -std=gnu11 -D_GNU_SOURCE -Wall -Wextra
PKG_CONFIG ?= pkg-config
LIBS = $(shell $(PKG_CONFIG) --cflags --libs libsystemd libcrypto)
SAN = -fsanitize=address,undefined -fno-sanitize-recover=undefined

all: fresh-ssh

fresh-ssh: main.c key.c key.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ main.c key.c $(LIBS)

fresh-ssh-san: main.c key.c key.h
	$(CC) $(CFLAGS) $(SAN) -o $@ main.c key.c $(LIBS)

test-key: tests/test-key.c key.c key.h
	$(CC) $(CFLAGS) $(SAN) -o $@ $< key.c $(LIBS)

fuzz-key: tests/fuzz-key.c key.c key.h
	clang $(CFLAGS) -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined -o $@ $< key.c $(LIBS)

check: test-key
	sh tests/make-keys.sh test-keys
	./test-key test-keys

install: all
	install -D -m 0755 fresh-ssh $(DESTDIR)/usr/libexec/fresh-ssh
	install -D -m 0644 fresh-ssh.service $(DESTDIR)/usr/lib/systemd/system/fresh-ssh.service
	install -D -m 0644 sshd-socket.conf $(DESTDIR)/usr/lib/systemd/system/sshd.socket.d/fresh.conf
	install -D -m 0644 org.asteroidos.Ssh1.conf $(DESTDIR)/usr/share/dbus-1/system.d/org.asteroidos.Ssh1.conf
	install -D -m 0644 org.asteroidos.Ssh1.service $(DESTDIR)/usr/share/dbus-1/system-services/org.asteroidos.Ssh1.service
	install -d $(DESTDIR)/etc/systemd/system-generators
	ln -sf /dev/null $(DESTDIR)/etc/systemd/system-generators/systemd-ssh-generator

clean:
	rm -rf fresh-ssh fresh-ssh-san test-key fuzz-key test-keys

.PHONY: all check install clean

CFLAGS ?= -O2 -Wall -Wextra
# Hardening (added on top of the user's CFLAGS/LDFLAGS)
HARDEN_CFLAGS = -fstack-protector-strong -fstack-clash-protection -D_FORTIFY_SOURCE=3 -fPIE
HARDEN_LDFLAGS = -pie -Wl,-z,relro,-z,now,-z,noexecstack
PREFIX ?= $(HOME)/.local
AUTOSTART ?= $(HOME)/.config/autostart

hbtray: hbtray.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(HARDEN_CFLAGS) -o $@ $< $(LDFLAGS) $(HARDEN_LDFLAGS) $(shell pkg-config --cflags --libs libsystemd)
	strip $@

install: hbtray
	install -Dm755 hbtray $(DESTDIR)$(PREFIX)/bin/hbtray
	mkdir -p $(DESTDIR)$(AUTOSTART)
	sed 's|@BINDIR@|$(PREFIX)/bin|' hbtray.desktop.in > $(DESTDIR)$(AUTOSTART)/hbtray.desktop
	chmod 644 $(DESTDIR)$(AUTOSTART)/hbtray.desktop

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/hbtray $(DESTDIR)$(AUTOSTART)/hbtray.desktop

# SteelSeries dongle access for the logged-in user (one-time, needs sudo)
install-udev:
	sudo install -Dm644 70-hbtray-steelseries.rules /etc/udev/rules.d/70-hbtray-steelseries.rules
	sudo udevadm control --reload
	sudo udevadm trigger --subsystem-match=hidraw --action=change

clean:
	rm -f hbtray

.PHONY: install uninstall install-udev clean

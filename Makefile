# SPDX-License-Identifier: 0BSD

PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
MANDIR ?= $(PREFIX)/share/man
PKG_CONFIG ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner
CC ?= cc

PKGS = wayland-client xcb xcb-shape xcb-randr xcb-render xcb-keysyms xkbcommon pixman-1 fcft libpng dbus-1
LAYER_SHELL_XML = protocols/wlr-layer-shell-unstable-v1.xml

CFLAGS ?= -O2
WARNFLAGS = -Wall -Wextra -Wno-unused-parameter
BASE_CFLAGS = -std=c11 -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -I. -Isrc $(WARNFLAGS) $(CFLAGS)

GEN_FILES = xdg-shell-client-protocol.h xdg-shell-protocol.c \
	wlr-layer-shell-unstable-v1-client-protocol.h \
	wlr-layer-shell-unstable-v1-protocol.c

CORE_SRCS = src/theme.c src/ui_draw.c src/ipc.c src/desktop_apps.c src/dock_config.c src/dock_icons.c \
	src/dock_smart.c src/wallpapers.c src/audio.c src/notif.c src/notif_dbus.c src/view_audio.c \
	src/view_notif.c src/views.c
BACKEND_SRCS = src/backend_wayland.c src/backend_x11.c src/main.c
PROTO_SRCS = xdg-shell-protocol.c wlr-layer-shell-unstable-v1-protocol.c

all: curve-shell

xdg-shell-client-protocol.h:
	xml="$$($(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml"; \
	$(WAYLAND_SCANNER) client-header "$$xml" $@

xdg-shell-protocol.c:
	xml="$$($(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml"; \
	$(WAYLAND_SCANNER) private-code "$$xml" $@

wlr-layer-shell-unstable-v1-client-protocol.h: $(LAYER_SHELL_XML)
	$(WAYLAND_SCANNER) client-header $(LAYER_SHELL_XML) $@

wlr-layer-shell-unstable-v1-protocol.c: $(LAYER_SHELL_XML)
	$(WAYLAND_SCANNER) private-code $(LAYER_SHELL_XML) $@

curve-shell: $(CORE_SRCS) $(BACKEND_SRCS) $(GEN_FILES)
	$(CC) $(BASE_CFLAGS) $$($(PKG_CONFIG) --cflags $(PKGS)) \
		-o $@ $(CORE_SRCS) $(BACKEND_SRCS) $(PROTO_SRCS) \
		$(LDFLAGS) $$($(PKG_CONFIG) --libs $(PKGS)) -lm -ldl

test_curve_shell: tests/test_curve_shell.c $(CORE_SRCS)
	$(CC) $(BASE_CFLAGS) $$($(PKG_CONFIG) --cflags $(PKGS)) \
		-o $@ tests/test_curve_shell.c $(CORE_SRCS) \
		$(LDFLAGS) $$($(PKG_CONFIG) --libs $(PKGS)) -lm -ldl

test_audio: tests/test_audio.c src/audio.c
	$(CC) $(BASE_CFLAGS) -o $@ tests/test_audio.c src/audio.c $(LDFLAGS)

test_notif: tests/test_notif.c src/notif.c src/notif_dbus.c src/ipc.c
	$(CC) $(BASE_CFLAGS) $$($(PKG_CONFIG) --cflags dbus-1) \
		-o $@ tests/test_notif.c src/notif.c src/notif_dbus.c src/ipc.c \
		$(LDFLAGS) $$($(PKG_CONFIG) --libs dbus-1)

check: curve-shell test_curve_shell test_audio test_notif
	./test_curve_shell
	./test_audio
	./test_notif
	./curve-shell --help >/dev/null
	./curve-shell --version >/dev/null
	./bin/curve-palette --help >/dev/null
	./bin/curve-palette --version >/dev/null
	./bin/curve-palette --list | grep -q '\[WORKSPACE\]'
	./bin/curve-palette --list | grep -q '\[POWER\]'
	./bin/curve-palette --list | grep -q 'Wallpaper Picker'
	if command -v oksh >/dev/null 2>&1; then oksh -n bin/curve-palette; fi
	if command -v mandoc >/dev/null 2>&1; then mandoc -Tlint -Wwarning man/curve-shell.1 && mandoc -Tlint -Wwarning man/curve-palette.1; fi

install: curve-shell
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(MANDIR)/man1 \
		$(DESTDIR)$(PREFIX)/share/licenses/curve-shell
	install -m 755 curve-shell $(DESTDIR)$(BINDIR)/curve-shell
	install -m 755 bin/curve-palette $(DESTDIR)$(BINDIR)/curve-palette
	install -m 644 man/curve-shell.1 $(DESTDIR)$(MANDIR)/man1/curve-shell.1
	install -m 644 man/curve-palette.1 $(DESTDIR)$(MANDIR)/man1/curve-palette.1
	install -m 644 COPYING $(DESTDIR)$(PREFIX)/share/licenses/curve-shell/COPYING
	install -m 644 protocols/wlr-layer-shell-unstable-v1.xml \
		$(DESTDIR)$(PREFIX)/share/licenses/curve-shell/wlr-layer-shell-unstable-v1.xml

clean:
	rm -f curve-shell test_curve_shell test_audio test_notif $(GEN_FILES)

.PHONY: all check install clean

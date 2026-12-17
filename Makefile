# fcft is linked directly: its .pc pulls in tllist, a header-only build dep.
VERSION = 0.1
PREFIX  = /usr/local
MANPREFIX = $(PREFIX)/share/man
ACTIONS = lock caffeine quit logout suspend reboot poweroff
PKG_CONFIG = pkg-config
PKGS    = wayland-client pixman-1 libpng
WP      := $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)

# DEBUG=1 make: symbols and debugger-friendly optimisation; the default is stripped -O2
ifdef DEBUG
OPT     = -Og -g
else
OPT     = -O2
STRIP   = -s
endif

XMLS    = protocols/wlr-layer-shell-unstable-v1.xml \
          protocols/wlr-foreign-toplevel-management-unstable-v1.xml \
          $(WP)/stable/xdg-shell/xdg-shell.xml \
          $(WP)/stable/viewporter/viewporter.xml \
          $(WP)/stable/tablet/tablet-v2.xml \
          $(WP)/staging/cursor-shape/cursor-shape-v1.xml \
          $(WP)/staging/ext-workspace/ext-workspace-v1.xml \
          $(WP)/staging/fractional-scale/fractional-scale-v1.xml \
          $(WP)/unstable/idle-inhibit/idle-inhibit-unstable-v1.xml \
          $(WP)/unstable/xdg-output/xdg-output-unstable-v1.xml
HDRS    = $(patsubst %.xml,protocols/%-client-protocol.h,$(notdir $(XMLS)))
SRCS    = $(patsubst %.xml,protocols/%-protocol.c,$(notdir $(XMLS)))
vpath %.xml $(sort $(dir $(XMLS)))

ICFLAGS = -Iprotocols -std=c11 -pedantic -Wall -Wextra -Wno-unused-parameter $(OPT) \
          -D_GNU_SOURCE -DVERSION=\"$(VERSION)\" \
          `$(PKG_CONFIG) --cflags $(PKGS)` $(CPPFLAGS) $(CFLAGS)
ILIBS   = $(STRIP) $(LDFLAGS) `$(PKG_CONFIG) --libs $(PKGS)` -lfcft -lm

all: ivory

ivory: ivory.c config.h $(HDRS) $(SRCS)
	$(CC) $(ICFLAGS) -o $@ ivory.c $(SRCS) $(ILIBS)

protocols/%-client-protocol.h: %.xml
	wayland-scanner client-header $< $@

protocols/%-protocol.c: %.xml
	wayland-scanner private-code $< $@

clean:
	rm -f ivory protocols/*-protocol.h protocols/*-protocol.c

test:
	sh test/run.sh

install: ivory
	install -Dm755 ivory $(DESTDIR)$(PREFIX)/bin/ivory
	install -Dm755 ivory-menu $(DESTDIR)$(PREFIX)/bin/ivory-menu
	install -Dm644 ivory.1 $(DESTDIR)$(MANPREFIX)/man1/ivory.1
	install -Dm644 ivory-menu.1 $(DESTDIR)$(MANPREFIX)/man1/ivory-menu.1
	install -d $(DESTDIR)$(PREFIX)/share/applications
	for a in $(ACTIONS); do \
		printf '[Desktop Entry]\nType=Application\nName=⏻ %s\nExec=ivory-menu %s\n' \
			"$$(echo $$a | sed 's/^./\U&/')" $$a > $(DESTDIR)$(PREFIX)/share/applications/ivory-$$a.desktop; \
	done

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/ivory $(DESTDIR)$(PREFIX)/bin/ivory-menu \
	      $(DESTDIR)$(MANPREFIX)/man1/ivory.1 $(DESTDIR)$(MANPREFIX)/man1/ivory-menu.1
	for a in $(ACTIONS); do rm -f $(DESTDIR)$(PREFIX)/share/applications/ivory-$$a.desktop; done

.PHONY: all clean test install uninstall

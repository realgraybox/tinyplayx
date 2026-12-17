CC      = gcc
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
MANDIR ?= $(DATADIR)/man
ICONDIR = $(DATADIR)/icons/hicolor
ICON_SIZES = 16 22 24 32 48 64 128 256
APPID   = io.github.realgraybox.tinyplayx

TARGET  = tinyplayx
SRCS    = tinyplayx.c
OBJS    = $(SRCS:.c=.o)

# Keep the previous behaviour: i386 toolchains link statically unless told otherwise.
TARGET_MACHINE := $(shell $(CC) -dumpmachine)
ifneq ($(findstring i386,$(TARGET_MACHINE)),)
    STATIC ?= 1
endif

CFLAGS  ?= -Os
CFLAGS  += -Wall -Wextra -Wshadow -Wformat=2 -std=gnu99 \
           -ffunction-sections -fdata-sections
CPPFLAGS += -I. -Ixbmfont
LDFLAGS += -Wl,--gc-sections,--sort-common,-s
LDLIBS  ?= -lX11

ifeq ($(STATIC),1)
    LDFLAGS += -static
endif

# make ALL_FONTS=1: font = 5x8, 6x10, 7x14, 9x15, 9x18 or 10x20 in the rc file
# (adds 3-16 KB each). The default build has 6x13 and its bold.
ifeq ($(ALL_FONTS),1)
    CPPFLAGS += -DXP_ALL_FONTS
endif

.PHONY: all clean install install-bin uninstall rc icons

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

tinyplayx.o: tinyplayx.c xfileselect.c xfileselect.h xbmfont/xbmfont.h

# an rc file with every setting at its default, to edit
rc: $(TARGET)
	./$(TARGET) -c /dev/null -d > tinyplayxrc.example

# Menu and icon caches: refreshed after a direct install or uninstall, not
# into a package (DESTDIR); the package manager does that.
UPDATE_CACHES = @if [ -z "$(DESTDIR)" ]; then \
		command -v update-desktop-database >/dev/null && update-desktop-database -q $(DATADIR)/applications; \
		command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q -t $(ICONDIR); \
		true; \
	fi

# make install: the program, its menu entry (desktop file), icons, man page
# and AppStream data. make install-bin: the program only.
install: install-bin
	install -d $(DESTDIR)$(DATADIR)/applications $(DESTDIR)$(DATADIR)/pixmaps \
		$(DESTDIR)$(ICONDIR)/scalable/apps $(DESTDIR)$(MANDIR)/man1 $(DESTDIR)$(DATADIR)/metainfo
	install -m 644 desktop/tinyplayx.desktop $(DESTDIR)$(DATADIR)/applications/
	for s in $(ICON_SIZES); do \
		install -d $(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps && \
		install -m 644 desktop/icons/tinyplayx-$$s.png $(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps/tinyplayx.png || exit 1; \
	done
	install -m 644 desktop/tinyplayx.svg $(DESTDIR)$(ICONDIR)/scalable/apps/
	install -m 644 desktop/icons/tinyplayx-48.png $(DESTDIR)$(DATADIR)/pixmaps/tinyplayx.png
	install -m 644 tinyplayx.1 $(DESTDIR)$(MANDIR)/man1/
	install -m 644 desktop/$(APPID).metainfo.xml $(DESTDIR)$(DATADIR)/metainfo/
	$(UPDATE_CACHES)

install-bin: $(TARGET)
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(TARGET) $(DESTDIR)$(BINDIR)/

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(TARGET)
	rm -f $(DESTDIR)$(DATADIR)/applications/tinyplayx.desktop
	for s in $(ICON_SIZES); do rm -f $(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps/tinyplayx.png; done
	rm -f $(DESTDIR)$(ICONDIR)/scalable/apps/tinyplayx.svg
	rm -f $(DESTDIR)$(DATADIR)/pixmaps/tinyplayx.png
	rm -f $(DESTDIR)$(MANDIR)/man1/tinyplayx.1
	rm -f $(DESTDIR)$(DATADIR)/metainfo/$(APPID).metainfo.xml
	$(UPDATE_CACHES)

# the PNG icons from desktop/tinyplayx.svg (needs rsvg-convert)
icons:
	for s in $(ICON_SIZES); do \
		rsvg-convert -w $$s -h $$s desktop/tinyplayx.svg -o desktop/icons/tinyplayx-$$s.png || exit 1; \
	done

clean:
	rm -f $(TARGET) $(OBJS)

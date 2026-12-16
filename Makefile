CC      = gcc
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin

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

.PHONY: all clean install uninstall rc

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

tinyplayx.o: tinyplayx.c xfileselect.c xfileselect.h xbmfont/xbmfont.h

# an rc file with every setting at its default, to edit
rc: $(TARGET)
	./$(TARGET) -c /dev/null -d > tinyplayxrc.example

install: $(TARGET)
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(TARGET) $(DESTDIR)$(BINDIR)/

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(TARGET)

clean:
	rm -f $(TARGET) $(OBJS)

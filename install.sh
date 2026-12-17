#!/bin/sh
# install.sh - install (or with -u remove) tinyplayx: the program, its menu
# entry, icons, man page, AppStream data and documentation.
#
#   ./install.sh [-u]                      into /usr/local
#   PREFIX=/usr ./install.sh               e.g. Puppy: its menu is built from /usr/share
#   DESTDIR=pkg PREFIX=/usr ./install.sh   into a package tree (dir2pet ...)
#
# Works in the source folder (after make; make install runs it) and in an
# unpacked release archive, which has the same layout. Without DESTDIR the
# menu and icon caches are refreshed afterwards, where the tools exist.
# Also read: BINDIR, DATADIR, MANDIR.
set -e
cd "$(dirname "$0")"

uninstall=0
[ "$1" = "-u" ] && uninstall=1

PREFIX=${PREFIX:-/usr/local}
BINDIR=${BINDIR:-$PREFIX/bin}
DATADIR=${DATADIR:-$PREFIX/share}
MANDIR=${MANDIR:-$DATADIR/man}
ICONDIR=$DATADIR/icons/hicolor
D=${DESTDIR:-}
APPID=io.github.realgraybox.tinyplayx
SIZES="16 22 24 32 48 64 128 256"
DOCS="README.md LICENSE THIRD-PARTY-NOTICES tinyplayxrc.example"

# put FILE MODE DIR [NAME]
put() {
    if [ $uninstall = 1 ]; then
        rm -f "$D$3/${4:-$(basename "$1")}"
    else
        mkdir -p "$D$3"
        cp "$1" "$D$3/${4:-$(basename "$1")}"
        chmod "$2" "$D$3/${4:-$(basename "$1")}"
    fi
}

if [ $uninstall = 0 ] && [ ! -f tinyplayx ]; then
    echo "install.sh: no tinyplayx here: run make first" >&2
    exit 1
fi

put tinyplayx 755 "$BINDIR"
put desktop/tinyplayx.desktop 644 "$DATADIR/applications"
for s in $SIZES; do
    put "desktop/icons/tinyplayx-$s.png" 644 "$ICONDIR/${s}x$s/apps" tinyplayx.png
done
put desktop/tinyplayx.svg 644 "$ICONDIR/scalable/apps"
put desktop/icons/tinyplayx-48.png 644 "$DATADIR/pixmaps" tinyplayx.png
put tinyplayx.1 644 "$MANDIR/man1"
put "desktop/$APPID.metainfo.xml" 644 "$DATADIR/metainfo"
for f in $DOCS; do
    put "$f" 644 "$DATADIR/doc/tinyplayx"
done
[ $uninstall = 1 ] && rmdir "$D$DATADIR/doc/tinyplayx" 2>/dev/null || true

# Menu and icon caches: only for the system itself, not into a package
# (the package manager refreshes them).
if [ -z "$D" ]; then
    command -v update-desktop-database >/dev/null 2>&1 &&
        update-desktop-database -q "$DATADIR/applications" 2>/dev/null || true
    command -v gtk-update-icon-cache >/dev/null 2>&1 &&
        gtk-update-icon-cache -q -t "$ICONDIR" 2>/dev/null || true
fi

if [ $uninstall = 1 ]; then echo "tinyplayx removed from $D$PREFIX"
else echo "tinyplayx installed in $D$PREFIX"; fi

# tinyplayx
<img width="466" height="445" alt="tinyplayx" src="https://github.com/user-attachments/assets/d917024c-783f-48a2-972a-808ff8dfcbd4" />

A small X11 music player in front of [tinyplay](https://github.com/realgraybox/tinyplay).
One C file, Xlib only: no toolkit, no Python, no fonts or libraries needed on
the machine it runs on.

    tinyplayx [-c rcfile] [-d] [-e] [-n] [file | folder | playlist.m3u ...]
    tinyplayx -i file...

    -e   add the files without playing them
    -n   a new tinyplayx, even if one is running

- Playlist: add files, whole folders (with subfolders, in natural order:
  "2 x" before "10 x") and .m3u playlists; save the playlist as .m3u.
- Play, pause, stop, back, next; double-click or Enter plays a track.
  Back goes to the start of the track, or within its first 3 s to the one
  before, like tinyplay-ui.sh.
- Shuffle (each track once per round, back goes through what was played),
  repeat off / all / one. Repeat one uses `tinyplay -r -1`, so a loop has
  no gap.
- Volume and mute in tinyplay's 3 dB steps. They change the player's own
  volume (signals, as tinyctl.sh does) and carry over from track to track.
- Title and artist (ID3v1/v2.2-2.4, Vorbis comments in FLAC/Ogg/Opus, RIFF
  INFO, MIDI track name), format line and duration for the track playing,
  read from the file itself. `tinyplayx -i file...` prints them.
- Progress bar and time, as the player reports it (`-t`): exact also for
  MIDI, and from 0 again on each pass of a loop. Click or drag the bar to
  jump, or Shift+Left / Shift+Right for 10 s back / on: the player starts
  again at that point (`-s`). A paused track stays paused there.
- Drop files and folders from a file manager (XDND v5, from xpmdnd); they
  go in where they are dropped.
- File dialog: xfileselect, run in a child process, so playback and
  the next track carry on while it is open.
- Text: xbmfont, built in. UTF-8 names and tags (and old 8-bit names as
  Windows-1252), the same look on every X server; `scale = 2` (or `auto`)
  for large screens.
- Bottom bar: messages (a player's error output, what was added or saved),
  hints for the button or file under the pointer, and the "Save playlist
  as" prompt.
- Colours, font, size, engine, backend and more in an rc file.
- Remembers the playlist, volume, repeat, shuffle and position between
  sessions (`remember = 0` turns that off).
- Compact view (controls only), a key help page (`?`), media keys while
  the window has the focus, mouse wheel over the controls for volume.
- One tinyplayx per display: files opened while it runs (from a file
  manager, `tinyplayx song.mp3`) go to it and play, or with `-e` are only
  added; started from the menu, the running one comes to the front.
  `single_instance = 0` or `-n` for one more.
- Installs as a desktop application: menu entry, "Open with" for audio
  files, icons in all the usual sizes, and a man page. The window icon is
  drawn in the rc colours.
- Pausing from outside (`tinyctl.sh toggle`) is noticed, and so are volume
  changes (from the players' own messages). A player stopped from outside
  (`tinyctl.sh stop`, kill) stops playback; the next track does not start.

## Build

    make                      # 6x13 font (and its bold)
    make ALL_FONTS=1          # all xbmfont sizes, 5x8 to 10x20 (+57 KB)
    make STATIC=1             # static; i386 toolchains link statically anyway
    make CC=i386-linux-uclibc-gcc
    make rc                   # tinyplayxrc.example: every setting at its default

### Install

    make install                      # /usr/local
    make install PREFIX=/usr          # e.g. Puppy: its menu is built from /usr/share
    make install DESTDIR=pkg PREFIX=/usr   # into a package (dir2pet, ...)
    make install-bin                  # the program only
    make uninstall                    # the same PREFIX/DESTDIR as install

`make install` runs `install.sh`, which puts in:

    bin/tinyplayx
    share/applications/tinyplayx.desktop          menu entry, "Open with"
    share/icons/hicolor/{16..256}/apps/tinyplayx.png, scalable/apps/tinyplayx.svg
    share/pixmaps/tinyplayx.png                   48 px, for older window managers (JWM ...)
    share/man/man1/tinyplayx.1
    share/metainfo/io.github.realgraybox.tinyplayx.metainfo.xml   software centres
    share/doc/tinyplayx/                          README.md, LICENSE,
                                                  THIRD-PARTY-NOTICES, tinyplayxrc.example

and, without DESTDIR, refreshes the menu and icon caches where
`update-desktop-database` and `gtk-update-icon-cache` exist. Desktops pick
the new entry up by themselves; on Puppy, `fixmenus` and a restart of JWM
rebuild the menu. The desktop file's "Add to the playlist" action runs
`tinyplayx -e`.

tinyplayx needs tinyplay to play anything: `engine = tinyplay` in the rc
file finds it in PATH (or give its path).

### Release archives

    make dist VERSION=1.0.0 PLATFORM=i386-linux-uclibc-static

makes `tinyplayx-1.0.0-i386-linux-uclibc-static.tar.gz` and its `.sha256`:
the program as built, `install.sh`, the desktop files, icons, man page,
README, LICENSE, THIRD-PARTY-NOTICES and the example rc file, laid out as
in the source. Unpacked, it installs the same way:

    ./install.sh                       # /usr/local
    PREFIX=/usr ./install.sh
    ./install.sh -u                    # remove again

VERSION must be the one in tinyplayx.c (`tinyplayx --version`). A static
build contains the X libraries and the C library: THIRD-PARTY-NOTICES
has their licenses, and for uClibc (LGPL 2.1) its source goes with the
release as a download of its own.

The icons come from `desktop/tinyplayx.svg`; `make icons` makes the PNGs
again (rsvg-convert). The window icon is drawn by tinyplayx.c from the
same shapes, so a change to the one goes in the other too.

tinyplayx.c includes `xfileselect.c` (unchanged from realgraybox/xfileselect)
and `xbmfont/` (header and fonts from realgraybox/xbmfont).

Sizes, stripped: 169 KB static with 32-bit uClibc and a libX11 built
without XKB, XCMS and Xlib locales (see below); 244 KB the same with
x86-64 musl; 97 KB dynamic with x86-64 glibc.

### Opus

tinyplay is built without Opus by default (opusplay would add about
110 KB), and then answers an .opus file with "play it with opusplay":
tinyplayx shows that in the bottom bar and goes on to the next track. To
play Opus, build tinyplay with it:

    make multi OPUS=1          # in tinyplay (make clean first)

Or, to leave .opus files out of folders added, drop `.opus` from
`extensions` in the rc file.

### 32-bit builds and large inode numbers

A 32-bit program on a 64-bit kernel gets EOVERFLOW from readdir() and
stat() as soon as an inode number is above 2^32, which overlayfs (Bookworm
Puppy), XFS and btrfs hand out: folders then look empty, or end at the
first such entry. tinyplayx defines `_FILE_OFFSET_BITS 64`, but a C library
without large-file support (uClibc without `UCLIBC_HAS_LFS`) ignores that.
So tinyplayx reads folders with the kernel's `getdents64` itself (Linux 2.4
on), and where stat() overflows it asks open() whether a name is a folder
and lseek() for a file's size. A few macros route xfileselect.c through the
same code, so it works with any C library. A file larger than 2 GB still
needs large-file support to be opened at all.

### A small static libX11

A stock static libX11 adds about 900 KB: XOpenDisplay pulls in Xlib's locale
machinery, whose UTF-8 conversion tables alone are 430 KB. tinyplayx needs
none of it (xbmfont draws the text), so:

    ./configure --disable-shared --enable-static --disable-xkb \
        --disable-xlocale --disable-xcms --disable-xf86bigfont \
        --disable-loadable-i18n --disable-composecache

`--disable-xlocale` is marked experimental and libX11 1.8.7 then leaves
four symbols undefined. Link a file with these hooks (the Xlib part of the
program then comes to about 52 KB):

```c
#include <strings.h>
#include <stddef.h>
void *_XlcCurrentLC(void) { return NULL; }
int _XlcNCompareISOLatin1(const char *a, const char *b, int n) { return strncasecmp(a, b, n); }
void *_XrmInitParseInfo(void **state) { if (state) *state = NULL; return NULL; }
void *_Xi18n_lock, *_conv_lock;
```

## Settings

`tinyplayx -d` prints every setting in effect as an rc file:

    mkdir -p ~/.config/tinyplayx
    tinyplayx -d > ~/.config/tinyplayx/tinyplayxrc

The rc file is `$TINYPLAYXRC`, else `$XDG_CONFIG_HOME/tinyplayx/tinyplayxrc`
(`~/.config/tinyplayx/tinyplayxrc`), else `~/.tinyplayxrc`; `-c FILE` names one.
Lines are `key = value`; `#` starts a comment at the start of a line or
after a space. Colours are `#rrggbb`, `0xrrggbb` or X colour names, and the
file dialog uses them too. A light theme:

    background   = #fbfbf8
    foreground   = #202020
    dim          = #8a8a8a
    accent       = #c8501e
    select_bg    = #e4e0d8
    select_fg    = #000000
    panel_bg     = #efece6
    panel_fg     = #000000
    button_bg    = #ffffff
    button_fg    = #303030
    button_hover = #f4dccf
    button_on    = #f0b9a0
    status_bg    = #efece6
    status_fg    = #505050
    error        = #b00020
    border       = #c9c4bb

The session (playlist plus one `#TINYPLAYX` line of settings) is kept in
`~/.config/tinyplayx/state.m3u`, an ordinary playlist.

## Keys

    Enter, double-click   play the selected track
    Space, p              pause / go on
    s                     stop
    n, Right / b, Left    next / back
    Shift+Right / Left    10 s on / back (or click or drag the time bar)
    +  -  m               louder / softer / mute
    z  r                  shuffle on/off, repeat off/all/one
    Up Down PgUp PgDn     select; Home / End; j: the track playing
    Shift+Up, Shift+Down  move the selected track
    a  f  o               add files / a folder / a playlist
    w                     save the playlist (bottom bar; Enter, Esc, Ctrl+U)
    Delete, Shift+Delete  remove the selected track / clear the playlist
    c                     compact window
    ?, F1                 key help
    q                     quit (the session is kept)

The same, with the options and files, in `man tinyplayx`.

## How it drives tinyplay

Each track is one player process:
`tinyplay -v VOLUME [-m] -t [-s SECONDS] [-b BACKEND] [-r -1] FILE`. -m
starts it muted, -t makes it report the position ("NAME: time 12.5"),
which is the time shown, and -s starts it partway into the file: a jump
on the time bar stops the player and starts it again there. The players' "time" and "volume" lines are read as they come; their
other output is kept, and the last line is shown in the bottom bar if the
player fails. After ten failures in a row (or a whole playlist's worth)
tinyplayx stops instead of running through the list.

Pause is SIGSTOP/SIGCONT, volume SIGUSR1/SIGUSR2, mute SIGURG, stop SIGTERM
(followed by SIGCONT, so a paused player can end). tinyplayx waits for a
player it stops to exit before starting the next, so a device that only one
program can open (OSS, ALSA hw:) is free again. Two signals of the same
kind sent before the player has run count as one, so volume steps go out
30 ms apart, and steps made while paused are sent when playback goes on.

A player that ends by SIGTERM, SIGINT, SIGHUP or SIGKILL, or with status
130 or 143, was stopped from outside: playback stops there. A player that
ends normally (status 0) goes on to the next track.

The player is told to die with tinyplayx (PR_SET_PDEATHSIG, and it checks
getppid() after that, in case tinyplayx was already gone), so a crash or
kill of tinyplayx leaves no player behind; the file dialog likewise.

Older tinyplay players (before -m and -t, or before -s) answer those
options with their usage and status 2. tinyplayx then plays without them:
without -s, jumping is off (the bar says so); without -m and -t, the time
shown is counted from when the player started, and a track started muted
starts at -v 0 and is raised step by step when unmuted.

## One tinyplayx per display

The tinyplayx running owns the X selection `TINYPLAYX_INSTANCE`. A second
one started with files appends them to the `TINYPLAYX_COMMAND` property of
the owner's window (a mode letter: P play, E add, R raise; then each path,
made absolute, after a newline; then a 0 byte) and exits; started without
files, it only asks the running one to come to the front. Appending is one
X request, so several started at once (a file manager opening files one by
one) do not mix, and the owner reads and deletes the property in one
request. If the owner has just gone, the new one starts as usual. Nothing
but the X server is involved: no socket, no file, nothing left behind.

## Ideas for tinyplay that tinyplayx would use

- A signal for "end after this pass": switching repeat one off would then
  stop the loop at its end instead of at the next Next/Stop.

## Licence

tinyplayx.c: zlib - see LICENSE. The drag and drop code is from xpmdnd.
xfileselect.c/.h and xbmfont/ keep their own licences (zlib; the fonts are
public domain).

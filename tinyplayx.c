/*
 * tinyplayx.c - a small X11 front end for tinyplay
 *
 * Plays a playlist with the tinyplay players (one process per track) and
 * controls them the way tinyctl.sh does: SIGSTOP/SIGCONT for pause,
 * SIGUSR1/SIGUSR2/SIGURG for volume and mute, SIGTERM to stop.
 *
 *   tinyplayx [-c rcfile] [-d] [file | folder | playlist.m3u ...]
 *   tinyplayx -i file...
 *
 *   -c FILE   read this rc file instead of the default one
 *   -d        print the settings in effect, as an rc file, and exit
 *   -i FILE.. print the title, format and duration read from files
 *
 * Files named on the command line are added and the first one plays; with
 * none, the playlist of the last session comes back.
 *
 * Needs Xlib only. Text: xbmfont (fonts built in, UTF-8). File dialog:
 * xfileselect, run in a child process so playback goes on while it is open.
 * Drag and drop: XDND v5 target, from xpmdnd.
 *
 * zlib License - see LICENSE.
 */
#define _POSIX_C_SOURCE 200809L
/* 64-bit inode numbers and file sizes in 32-bit builds too. Without this a
   32-bit readdir()/stat() fails with EOVERFLOW on file systems that hand out
   inode numbers above 2^32 (overlayfs, XFS, btrfs ...): folders look empty.
   A C library without large-file support (uClibc without UCLIBC_HAS_LFS)
   ignores this, so folders are read with xfileselect's fc_dir_open() /
   fc_dir_next() (getdents64) and files looked at with its fc_stat(). */
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#define _DEFAULT_SOURCE         /* d_type in xfileselect (glibc, musl) */
#define _BSD_SOURCE             /* the same for older uClibc */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif
/* SA_RESTART is POSIX 2008; old uClibc hides it (see tinyplay's volume.h) */
#ifndef SA_RESTART
#define SA_RESTART 0x10000000
#endif

#define XBMFONT_STATIC
#define XBMFONT_IMPLEMENTATION
#include "xbmfont.h"
#include "fonts/xbf_fixed_6x13.h"
#include "fonts/xbf_fixed_6x13b.h"
#ifdef XP_ALL_FONTS
#include "fonts/xbf_fixed_5x8.h"
#include "fonts/xbf_fixed_6x10.h"
#include "fonts/xbf_fixed_7x14.h"
#include "fonts/xbf_fixed_9x15.h"
#include "fonts/xbf_fixed_9x18.h"
#include "fonts/xbf_fixed_10x20.h"
#endif

#define XP_NAME "tinyplayx"
#define XP_VERSION "1.0.0"

static const struct { const char *name; const xbf_font *font; } fonts[] = {
    { "6x13", &xbf_fixed_6x13 },
#ifdef XP_ALL_FONTS
    { "5x8", &xbf_fixed_5x8 },   { "6x10", &xbf_fixed_6x10 },
    { "7x14", &xbf_fixed_7x14 }, { "9x15", &xbf_fixed_9x15 },
    { "9x18", &xbf_fixed_9x18 }, { "10x20", &xbf_fixed_10x20 },
#endif
};
#define NFONTS (int)(sizeof fonts / sizeof *fonts)

/* ------------------------------------------------------------------------- */
/* Settings (rc file)                                                        */
/* ------------------------------------------------------------------------- */

enum { C_BG, C_FG, C_DIM, C_ACCENT, C_SEL_BG, C_SEL_FG, C_PANEL_BG, C_PANEL_FG,
       C_BTN_BG, C_BTN_FG, C_BTN_HOVER, C_BTN_ON, C_STATUS_BG, C_STATUS_FG,
       C_ERROR, C_BORDER, NCOL };
static const char *const col_key[NCOL] = {
    "background", "foreground", "dim", "accent", "select_bg", "select_fg",
    "panel_bg", "panel_fg", "button_bg", "button_fg", "button_hover",
    "button_on", "status_bg", "status_fg", "error", "border" };
static char col_str[NCOL][40] = {
    "#1c1c1c", "#d0d0d0", "#808080", "#5a9ae0", "#3a3a3a", "#ffffff",
    "#262626", "#ffffff", "#363636", "#e0e0e0", "#4a4a4a",
    "#2f5f8f", "#262626", "#b0b0b0", "#ff7a6a", "#444444" };
static unsigned long col[NCOL];

enum { REP_OFF, REP_ALL, REP_ONE };
static const char *const rep_name[3] = { "off", "all", "one" };

static struct {
    char engine[PATH_MAX];
    char backend[16];           /* "" = the player's own choice */
    char font[16];
    int  scale;                 /* 0 = from the screen height */
    int  bold_title;
    int  width, height;         /* for a 13 px font; grows with the font */
    int  volume;                /* percent at start (without saved state) */
    int  repeat, shuffle;
    int  remember;              /* keep the playlist between sessions */
    int  single_instance;       /* files opened go to the tinyplayx running */
    int  message_time;          /* seconds */
    char extensions[256];
    char start_dir[PATH_MAX];
} cfg;                          /* defaults: set_defaults() (keeps 8 KB of
                                   zeros out of the binary's data) */

static void set_defaults(void)
{
    strcpy(cfg.engine, "tinyplay");
    strcpy(cfg.font, "6x13");
    cfg.scale = 1;
    cfg.bold_title = 1;
    cfg.width = 460;
    cfg.height = 420;
    cfg.volume = 100;
    cfg.remember = 1;
    cfg.single_instance = 1;
    cfg.message_time = 5;
    strcpy(cfg.extensions, ".mp3,.flac,.ogg,.oga,.opus,.wav,.mid,.midi,.rmi,.kar");
}

/* The file dialog takes its colours from the same settings */
#define FC_NO_XBMFONT_IMPLEMENTATION
#define FC_FONT              xbf_fixed_6x13
#define FC_DEFAULT_WIDTH     520
#define FC_DEFAULT_HEIGHT    360
#define FC_HEADER_BG_COLOR   col_str[C_PANEL_BG]
#define FC_HEADER_FG_COLOR   col_str[C_PANEL_FG]
#define FC_LIST_BG_COLOR     col_str[C_BG]
#define FC_LIST_FG_COLOR     col_str[C_FG]
#define FC_LIST_SEL_BG_COLOR col_str[C_SEL_BG]
#define FC_LIST_SEL_FG_COLOR col_str[C_SEL_FG]
#define FC_STATUS_BG_COLOR   col_str[C_STATUS_BG]
#define FC_STATUS_FG_COLOR   col_str[C_STATUS_FG]
#define FC_SEPARATOR_COLOR   col_str[C_BORDER]
#include "xfileselect.c"

/* ------------------------------------------------------------------------- */
/* State                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *path;
    int name_off, name_len;     /* file name without extension, for the list */
    unsigned char played;       /* shuffle: played in this round */
} Track;

typedef struct {
    char title[256];            /* "Artist – Title", or "" */
    char info[128];             /* "MP3 · 44.1 kHz · 192 kbit/s · stereo" */
    long dur;                   /* ms, 0 = unknown */
} Info;

static Display *dpy;
static int scr;
static Window win;
static Pixmap back;
static GC gc;
static xbf_ctx *tx, *tb;        /* text, bold title */
static Atom a_wm_protocols, a_wm_delete, a_net_wm_name, a_utf8;
static Atom a_instance, a_command;      /* single instance: selection, file list */
static int win_w, win_h, back_w, back_h;
static int need_draw = 1, quit_now;

static Track *tr;
static int ntr, cap_tr;
static int cur = -1;            /* track playing or last played; -1 none */
static int next_after;          /* where to go on after cur was removed */
static int sel, top;
static int hist[256], nhist;    /* tracks played, for back in shuffle */
static Info info;

static pid_t player;            /* 0 = none */
static int player_fd = -1;      /* its stderr */
static char perr[512];
static int perr_n;
static char plast[512];         /* the player's last other line, shown if it fails */
static int paused, looping, fails;
static long long t_start, t_paused_at, t_paused_total, t_own_action;
static int vol_steps, muted, muted_start;  /* steps of -3 dB; 17 = silent */
static int old_engine;          /* the players have no -m / -t (before 12/2026) */
static int saw_usage;           /* the player printed its usage: an option it lacks */
static long pos_ms = -1;        /* position from -t ("NAME: time 12.5"); -1 none yet */
static int no_seek;             /* the players have no -s (start position) */
static int seek_used;           /* this player was started with -s */
static long long t_launch;      /* when this player was started */
static long long pos_at;        /* when it came */
static char sigq[64];           /* volume signals waiting to be sent */
static int sigq_n;
static long long sigq_next;

static pid_t dlg_pid;
static int dlg_fd = -1, dlg_kind, dlg_n;
static char dlg_buf[PATH_MAX];
static char last_dir[PATH_MAX];

static char msg_text[512];
static int msg_err;
static long long msg_until;

static int sig_pipe[2] = { -1, -1 };
static volatile sig_atomic_t got_quit;

static char rc_path[PATH_MAX], state_path[PATH_MAX];

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static long long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void msg(int err, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void msg(int err, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg_text, sizeof msg_text, fmt, ap);
    va_end(ap);
    msg_err = err;
    msg_until = now_ms() + (long long)cfg.message_time * (err ? 2000 : 1000);
    if (!dpy) fprintf(stderr, XP_NAME ": %s\n", msg_text);
    need_draw = 1;
}

static void copy(char *d, size_t n, const char *s)
{
    snprintf(d, n, "%s", s);
}

static char *trim(char *s)
{
    char *e;
    while (*s && isspace((unsigned char)*s)) s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* RFC 3986 percent-decoding. '+' is a literal plus in URIs (not a space). */
static char *uri_decode(const char *in)
{
    size_t n = strlen(in), i, j = 0;
    char *out = malloc(n + 1);
    if (!out) return NULL;
    for (i = 0; i < n; i++) {
        if (in[i] == '%' && i + 2 < n && hexval(in[i+1]) >= 0 && hexval(in[i+2]) >= 0) {
            out[j++] = (char)(hexval(in[i+1]) << 4 | hexval(in[i+2]));
            i += 2;
        } else {
            out[j++] = in[i];
        }
    }
    out[j] = '\0';
    return out;
}

/* "~/x" -> "$HOME/x" */
static void expand_home(char *p, size_t n)
{
    const char *h = getenv("HOME");
    char t[PATH_MAX];
    if (p[0] == '~' && (p[1] == '/' || !p[1]) && h) {
        snprintf(t, sizeof t, "%s%s", h, p + 1);
        copy(p, n, t);
    }
}

/* Path relative to `dir` (or the current folder) made absolute */
static void absolute(char *out, size_t n, const char *dir, const char *p)
{
    char cwd[PATH_MAX];
    if (p[0] == '/') { copy(out, n, p); return; }
    if (!dir) dir = getcwd(cwd, sizeof cwd) ? cwd : ".";
    snprintf(out, n, "%s/%s", dir, p[0] == '.' && p[1] == '/' ? p + 2 : p);
}

static int is_dir(const char *p)
{
    struct stat st;
    return fc_stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static void mkdirs(const char *path)        /* every folder above path */
{
    char t[PATH_MAX], *s;
    copy(t, sizeof t, path);
    for (s = t + 1; *s; s++)
        if (*s == '/') { *s = '\0'; mkdir(t, 0755); *s = '/'; }
}

/* Natural order: "2 x" before "10 x", case ignored */
static int natcmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            const char *ea, *eb;
            while (*a == '0' && isdigit((unsigned char)a[1])) a++;
            while (*b == '0' && isdigit((unsigned char)b[1])) b++;
            for (ea = a; isdigit((unsigned char)*ea); ea++) ;
            for (eb = b; isdigit((unsigned char)*eb); eb++) ;
            if (ea - a != eb - b) return (int)(ea - a) - (int)(eb - b);
            for (; a < ea; a++, b++) if (*a != *b) return *a - *b;
        } else {
            int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
            if (ca != cb) return ca - cb;
            a++, b++;
        }
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static int put_utf8(char *o, int room, unsigned long cp)
{
    if (cp < 0x80 && room > 1) { o[0] = (char)cp; return 1; }
    if (cp < 0x800 && room > 2) {
        o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 63)); return 2;
    }
    if (cp < 0x10000 && room > 3) {
        o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | (cp >> 6 & 63));
        o[2] = (char)(0x80 | (cp & 63)); return 3;
    }
    if (cp < 0x110000 && room > 4) {
        o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | (cp >> 12 & 63));
        o[2] = (char)(0x80 | (cp >> 6 & 63)); o[3] = (char)(0x80 | (cp & 63)); return 4;
    }
    return 0;
}

static void latin1_utf8(char *out, int n, const unsigned char *s, int len)
{
    int o = 0, i;
    for (i = 0; i < len && s[i]; i++) {
        int k = put_utf8(out + o, n - o, s[i]);
        if (!k) break;
        o += k;
    }
    out[o] = '\0';
}

/* be: -1 = look for a BOM (default little endian), 0 = LE, 1 = BE */
static void utf16_utf8(char *out, int n, const unsigned char *s, int len, int be)
{
    int o = 0, i = 0;
    if (be < 0) {
        be = 0;
        if (len >= 2 && s[0] == 0xFE && s[1] == 0xFF) { be = 1; i = 2; }
        else if (len >= 2 && s[0] == 0xFF && s[1] == 0xFE) i = 2;
    }
    for (; i + 1 < len; i += 2) {
        unsigned long c = be ? (unsigned)s[i] << 8 | s[i+1] : (unsigned)s[i+1] << 8 | s[i];
        int k;
        if (!c) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) {
            unsigned long d = be ? (unsigned)s[i+2] << 8 | s[i+3] : (unsigned)s[i+3] << 8 | s[i+2];
            if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
        }
        if (!(k = put_utf8(out + o, n - o, c))) break;
        o += k;
    }
    out[o] = '\0';
}

/* ------------------------------------------------------------------------- */
/* rc file                                                                   */
/* ------------------------------------------------------------------------- */

static int parse_bool(const char *v)
{
    return !strcasecmp(v, "1") || !strcasecmp(v, "yes") || !strcasecmp(v, "on") ||
           !strcasecmp(v, "true");
}

static void set_option(const char *k, char *v, const char *where, int line)
{
    int i;
    for (i = 0; i < NCOL; i++) {
        if (strcmp(k, col_key[i])) continue;
        if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) snprintf(col_str[i], sizeof col_str[i], "#%s", v + 2);
        else copy(col_str[i], sizeof col_str[i], v);
        return;
    }
    if (!strcmp(k, "engine")) { copy(cfg.engine, sizeof cfg.engine, v); expand_home(cfg.engine, sizeof cfg.engine); }
    else if (!strcmp(k, "backend")) copy(cfg.backend, sizeof cfg.backend, strcmp(v, "auto") ? v : "");
    else if (!strcmp(k, "font")) copy(cfg.font, sizeof cfg.font, v);
    else if (!strcmp(k, "scale")) cfg.scale = strcmp(v, "auto") ? clampi(atoi(v), 1, 8) : 0;
    else if (!strcmp(k, "bold_title")) cfg.bold_title = parse_bool(v);
    else if (!strcmp(k, "width")) cfg.width = clampi(atoi(v), 200, 4000);
    else if (!strcmp(k, "height")) cfg.height = clampi(atoi(v), 120, 4000);
    else if (!strcmp(k, "volume")) cfg.volume = clampi(atoi(v), 0, 100);
    else if (!strcmp(k, "repeat")) cfg.repeat = !strcmp(v, "all") ? REP_ALL : !strcmp(v, "one") ? REP_ONE : REP_OFF;
    else if (!strcmp(k, "shuffle")) cfg.shuffle = parse_bool(v);
    else if (!strcmp(k, "remember")) cfg.remember = parse_bool(v);
    else if (!strcmp(k, "single_instance")) cfg.single_instance = parse_bool(v);
    else if (!strcmp(k, "message_time")) cfg.message_time = clampi(atoi(v), 1, 60);
    else if (!strcmp(k, "extensions")) copy(cfg.extensions, sizeof cfg.extensions, v);
    else if (!strcmp(k, "start_dir")) { copy(cfg.start_dir, sizeof cfg.start_dir, v); expand_home(cfg.start_dir, sizeof cfg.start_dir); }
    else msg(1, "%s:%d: unknown setting \"%s\"", where, line, k);
}

static void read_rc(const char *path, int must)
{
    FILE *f = fopen(path, "r");
    char l[PATH_MAX + 64], *k, *v, *eq;
    int line = 0;
    if (!f) {
        if (must) msg(1, "%s: %s", path, strerror(errno));
        return;
    }
    while (fgets(l, sizeof l, f)) {
        line++;
        k = trim(l);
        if (!*k || *k == '#' || *k == ';') continue;
        if (!(eq = strchr(k, '='))) { msg(1, "%s:%d: no '='", path, line); continue; }
        *eq = '\0';
        k = trim(k);
        v = trim(eq + 1);
        for (eq = v; *eq; eq++)                 /* "value  # comment" */
            if (*eq == '#' && eq > v && isspace((unsigned char)eq[-1])) { *eq = '\0'; v = trim(v); break; }
        if (v[0] == '"' && v[1] && v[strlen(v) - 1] == '"') { v[strlen(v) - 1] = '\0'; v++; }
        set_option(k, v, path, line);
    }
    fclose(f);
}

static void dump_rc(FILE *f)
{
    int i;
    fprintf(f, "# %s %s settings: key = value. Lines starting with # are comments;\n"
               "# so is the rest of a line after a space and #.\n"
               "# Read from $TINYPLAYXRC, else $XDG_CONFIG_HOME/tinyplayx/tinyplayxrc\n"
               "# (~/.config/tinyplayx/tinyplayxrc), else ~/.tinyplayxrc.\n\n", XP_NAME, XP_VERSION);
    fprintf(f, "# the player: tinyplay (searched in PATH) or a path to it\nengine = %s\n", cfg.engine);
    fprintf(f, "# auto, pulse, oss or tinyalsa\nbackend = %s\n", cfg.backend[0] ? cfg.backend : "auto");
    fprintf(f, "# built-in fonts:");
    for (i = 0; i < NFONTS; i++) fprintf(f, " %s", fonts[i].name);
    fprintf(f, " (make ALL_FONTS=1 for all)\nfont = %s\n", cfg.font);
    fprintf(f, "# whole-number font scaling, or auto (from the screen height)\nscale = ");
    if (cfg.scale) fprintf(f, "%d\n", cfg.scale); else fprintf(f, "auto\n");
    fprintf(f, "# the title of the track playing in bold (with font 6x13)\nbold_title = %d\n", cfg.bold_title);
    fprintf(f, "# window size for a 13 px font; grows with the font\nwidth = %d\nheight = %d\n", cfg.width, cfg.height);
    fprintf(f, "# volume in percent at start, when there is no saved session\nvolume = %d\n", cfg.volume);
    fprintf(f, "# off, all or one (one loops without gaps: tinyplay -r -1)\nrepeat = %s\n", rep_name[cfg.repeat]);
    fprintf(f, "shuffle = %d\n", cfg.shuffle);
    fprintf(f, "# keep the playlist, volume and position between sessions\nremember = %d\n", cfg.remember);
    fprintf(f, "# files opened while tinyplayx runs (file manager, menu) go to it\n"
               "# instead of starting another one; -n starts another anyway\nsingle_instance = %d\n",
            cfg.single_instance);
    fprintf(f, "# seconds a message stays in the bottom bar (errors twice as long)\nmessage_time = %d\n", cfg.message_time);
    fprintf(f, "# files added from folders (a file named on its own plays whatever its name)\nextensions = %s\n", cfg.extensions);
    fprintf(f, "# first folder of the file dialog; empty = home\nstart_dir = %s\n\n", cfg.start_dir);
    fprintf(f, "# Colours: #rrggbb, 0xrrggbb or an X colour name. The file dialog uses them too.\n");
    for (i = 0; i < NCOL; i++) fprintf(f, "%-12s = %s\n", col_key[i], col_str[i]);
}

static void config_paths(void)
{
    const char *h = getenv("HOME"), *x = getenv("XDG_CONFIG_HOME");
    char dir[PATH_MAX];
    if (!h) h = ".";
    if (x && *x) snprintf(dir, sizeof dir, "%s/tinyplayx", x);
    else snprintf(dir, sizeof dir, "%s/.config/tinyplayx", h);
    snprintf(state_path, sizeof state_path, "%s/state.m3u", dir);
    if (!rc_path[0]) {
        const char *e = getenv("TINYPLAYXRC");
        if (e && *e) copy(rc_path, sizeof rc_path, e);
        else {
            snprintf(rc_path, sizeof rc_path, "%s/tinyplayxrc", dir);
            if (access(rc_path, R_OK)) snprintf(rc_path, sizeof rc_path, "%s/.tinyplayxrc", h);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Playlist                                                                  */
/* ------------------------------------------------------------------------- */

static int ext_ok(const char *path)
{
    const char *e = strrchr(base_name(path), '.'), *p = cfg.extensions;
    size_t n;
    if (!e) return 0;
    n = strlen(e);
    while (*p) {
        const char *q = strchr(p, ',');
        size_t l = q ? (size_t)(q - p) : strlen(p);
        if (l == n && !strncasecmp(p, e, n)) return 1;
        p += l + (q != NULL);
    }
    return 0;
}

static int is_m3u(const char *p)
{
    const char *e = strrchr(base_name(p), '.');
    return e && (!strcasecmp(e, ".m3u") || !strcasecmp(e, ".m3u8"));
}

static int add_track(const char *path)
{
    Track *t;
    const char *b, *e;
    if (ntr == cap_tr) {
        int nc = cap_tr ? cap_tr * 2 : 64;
        Track *n = realloc(tr, (size_t)nc * sizeof *tr);
        if (!n) return 0;
        tr = n;
        cap_tr = nc;
    }
    t = &tr[ntr];
    if (!(t->path = strdup(path))) return 0;
    b = base_name(t->path);
    e = strrchr(b, '.');
    t->name_off = (int)(b - t->path);
    t->name_len = e && e > b ? (int)(e - b) : (int)strlen(b);
    t->played = 0;
    ntr++;
    need_draw = 1;
    return 1;
}

static int load_m3u(const char *path, int state);

/* A file, a folder (recursively, in natural order) or a playlist.
   explicit: a file named by the user plays whatever its extension. */
/* names[] entries are "T" + name, T the entry's FC_DT_* type: sorted by name */
static int natcmp_typed(const void *x, const void *y)
{
    return natcmp(*(char *const *)x + 1, *(char *const *)y + 1);
}

static void scan_progress(void);
static long long scan_next;     /* 0: a scan starts; then when to show progress */

/* A folder, recursively, in natural order. The type of each entry comes
   with the folder listing (getdents64), so a file costs no stat(); only
   links and entries of unknown type are looked at. */
static int add_dir(const char *path, int depth)
{
    FCDir *d;
    const char *name;
    char **names = NULL, buf[PATH_MAX];
    int n = 0, cap = 0, i, added = 0, type;
    if (depth > 16 || !(d = fc_dir_open(path))) return 0;
    while ((name = fc_dir_next(d, &type))) {         /* getdents64 (xfileselect) */
        size_t l;
        if (name[0] == '.') continue;
        if (n == cap) {
            char **nn = realloc(names, (size_t)(cap = cap ? cap * 2 : 64) * sizeof *names);
            if (!nn) break;
            names = nn;
        }
        l = strlen(name);
        if (!(names[n] = malloc(l + 2))) break;
        names[n][0] = (char)type;
        memcpy(names[n] + 1, name, l + 1);
        n++;
    }
    fc_dir_close(d);
    qsort(names, (size_t)n, sizeof *names, natcmp_typed);
    for (i = 0; i < n; i++) {
        int t = (unsigned char)names[i][0];
        snprintf(buf, sizeof buf, "%s/%s", path, names[i] + 1);
        free(names[i]);
        if (t == FC_DT_DIR) added += add_dir(buf, depth + 1);
        else if (t != FC_DT_UNKNOWN && t != FC_DT_LNK) added += ext_ok(buf) && add_track(buf);
        else if (is_dir(buf)) added += add_dir(buf, depth + 1);     /* link, or type unknown */
        else added += ext_ok(buf) && add_track(buf);
        scan_progress();
    }
    free(names);
    return added;
}

/* A file, a folder or a playlist.
   explicit: a file named by the user plays whatever its extension. */
static int add_path(const char *path, int explicit, int depth)
{
    struct stat st;
    if (fc_stat(path, &st)) {
        msg(1, "%s: %s", base_name(path), strerror(errno));
        return 0;
    }
    if (S_ISDIR(st.st_mode)) return add_dir(path, depth);
    if (is_m3u(path)) return load_m3u(path, 0);
    if (explicit || ext_ok(path)) return add_track(path);
    return 0;
}

/* Add a path given by the user: made absolute first */
static int add_user_path(const char *p)
{
    char abs[PATH_MAX];
    absolute(abs, sizeof abs, NULL, p);
    return add_path(abs, 1, 0);
}

static void rotate_in(int from, int at);

/* state != 0: the session file, with its #TINYPLAYX settings line */
static int load_m3u(const char *path, int state)
{
    FILE *f = fopen(path, "r");
    char l[PATH_MAX + 64], dir[PATH_MAX], abs[PATH_MAX], *s, *slash;
    int added = 0, missing = 0;
    if (!f) {
        if (!state) msg(1, "%s: %s", base_name(path), strerror(errno));
        return 0;
    }
    copy(dir, sizeof dir, path);
    if ((slash = strrchr(dir, '/'))) *slash = '\0';
    else copy(dir, sizeof dir, ".");
    while (fgets(l, sizeof l, f)) {
        s = trim(l);
        if (!strncmp(s, "\xEF\xBB\xBF", 3)) s += 3;
        if (state && !strncmp(s, "#TINYPLAYX ", 11)) {
            /* "vol=N mute=N repeat=N shuffle=N cur=N sel=N top=N", in this order */
            static const char *const keys[7] = { "vol=", "mute=", "repeat=", "shuffle=", "cur=", "sel=", "top=" };
            int v[7] = { 0, 0, 0, 0, -1, 0, 0 }, k;
            char *q = s + 11;
            for (k = 0; k < 7; k++) {
                char *e = strstr(q, keys[k]);
                if (!e) break;
                v[k] = (int)strtol(e + strlen(keys[k]), &q, 10);
            }
            vol_steps = clampi(v[0], 0, 17);
            muted = v[1] != 0;
            cfg.repeat = clampi(v[2], 0, 2);
            cfg.shuffle = v[3] != 0;
            cur = v[4];
            sel = v[5];
            top = v[6];
            continue;
        }
        if (state && !strncmp(s, "#TINYPLAYX-DIR ", 15)) { copy(last_dir, sizeof last_dir, s + 15); continue; }
        if (!*s || *s == '#') continue;
        if (!strncmp(s, "file://", 7)) {
            char *p = s + 7, *dec;
            while (*p && *p != '/') p++;
            if ((dec = uri_decode(p))) { copy(abs, sizeof abs, dec); free(dec); }
        } else {
            absolute(abs, sizeof abs, dir, s);
        }
        if (access(abs, R_OK)) { missing++; continue; }
        added += is_dir(abs) ? add_path(abs, 0, 1) : add_track(abs);
    }
    fclose(f);
    if (missing && !state) msg(1, "%s: %d missing file%s skipped", base_name(path), missing, missing == 1 ? "" : "s");
    return added;
}

static int save_m3u(const char *path, int state)
{
    FILE *f;
    int i;
    mkdirs(path);
    if (!(f = fopen(path, "w"))) {
        if (!state) msg(1, "%s: %s", path, strerror(errno));
        return 0;
    }
    fprintf(f, "#EXTM3U\n");
    if (state) {
        fprintf(f, "#TINYPLAYX vol=%d mute=%d repeat=%d shuffle=%d cur=%d sel=%d top=%d\n",
                vol_steps, muted, cfg.repeat, cfg.shuffle, cur, sel, top);
        if (last_dir[0]) fprintf(f, "#TINYPLAYX-DIR %s\n", last_dir);
    }
    for (i = 0; i < ntr; i++) fprintf(f, "%s\n", tr[i].path);
    if (fclose(f)) {
        if (!state) msg(1, "%s: %s", path, strerror(errno));
        return 0;
    }
    return 1;
}

/* Index bookkeeping for removing / moving tracks */
static int fix_removed(int idx, int i) { return idx == i ? -1 : idx > i ? idx - 1 : idx; }

static void remove_track(int i)
{
    int k, n = 0;
    if (i < 0 || i >= ntr) return;
    free(tr[i].path);
    memmove(tr + i, tr + i + 1, (size_t)(ntr - i - 1) * sizeof *tr);
    ntr--;
    if (cur == i) next_after = i;
    cur = fix_removed(cur, i);
    for (k = 0; k < nhist; k++)
        if ((hist[n] = fix_removed(hist[k], i)) >= 0) n++;
    nhist = n;
    if (sel > i || sel >= ntr) sel--;
    if (sel < 0) sel = 0;
    need_draw = 1;
}

static void clear_tracks(void)
{
    while (ntr) free(tr[--ntr].path);
    cur = -1;
    next_after = 0;
    sel = top = nhist = 0;
    need_draw = 1;
}

static int swap_idx(int idx, int a, int b) { return idx == a ? b : idx == b ? a : idx; }

static void move_track(int i, int d)
{
    int j = i + d, k;
    Track t;
    if (i < 0 || j < 0 || i >= ntr || j >= ntr) return;
    t = tr[i]; tr[i] = tr[j]; tr[j] = t;
    cur = swap_idx(cur, i, j);
    for (k = 0; k < nhist; k++) hist[k] = swap_idx(hist[k], i, j);
    sel = j;
    need_draw = 1;
}

/* Tracks [from, ntr) were just appended: move them to position `at` */
static void rotate_in(int from, int at)
{
    int n = ntr - from, k;
    Track *tmp;
    if (n <= 0 || at >= from || at < 0 || !(tmp = malloc((size_t)n * sizeof *tmp))) return;
    memcpy(tmp, tr + from, (size_t)n * sizeof *tr);
    memmove(tr + at + n, tr + at, (size_t)(from - at) * sizeof *tr);
    memcpy(tr + at, tmp, (size_t)n * sizeof *tr);
    free(tmp);
    if (cur >= at) cur += n;
    if (next_after > at) next_after += n;
    for (k = 0; k < nhist; k++) if (hist[k] >= at) hist[k] += n;
    sel = at;
}

/* ------------------------------------------------------------------------- */
/* What is playing: tags, duration, format (read from the file itself)       */
/* ------------------------------------------------------------------------- */

static unsigned le16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }
static unsigned long le32(const unsigned char *p) { return le16(p) | (unsigned long)le16(p + 2) << 16; }
static unsigned long be32(const unsigned char *p)
{
    return (unsigned long)p[0] << 24 | (unsigned long)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}
static unsigned long long le64(const unsigned char *p)
{
    return le32(p) | (unsigned long long)le32(p + 4) << 32;
}

static long file_size(FILE *f)
{
    long n;
    if (fseek(f, 0, SEEK_END)) return 0;
    n = ftell(f);
    return n < 0 ? 0 : n;
}

static void fmt_rate(char *o, size_t n, long sr)
{
    if (sr % 1000 == 0) snprintf(o, n, "%ld kHz", sr / 1000);
    else snprintf(o, n, "%ld.%ld kHz", sr / 1000, sr % 1000 / 100);
}

static const char *chans(int c)
{
    static char b[16];
    if (c == 1) return "mono";
    if (c == 2) return "stereo";
    snprintf(b, sizeof b, "%d ch", c);
    return b;
}

static void set_title(Info *in, const char *artist, const char *title)
{
    if (*artist && *title) snprintf(in->title, sizeof in->title, "%s \xE2\x80\x93 %s", artist, title);
    else copy(in->title, sizeof in->title, *title ? title : "");
}

/* ID3v2 text frame */
static void id3_text(char *out, int n, const unsigned char *b, int len)
{
    if (len < 1) { *out = '\0'; return; }
    switch (b[0]) {
    case 1: utf16_utf8(out, n, b + 1, len - 1, -1); break;
    case 2: utf16_utf8(out, n, b + 1, len - 1, 1); break;
    case 3: { int k = len - 1 < n - 1 ? len - 1 : n - 1;
              memcpy(out, b + 1, (size_t)k); out[k] = '\0'; break; }
    default: latin1_utf8(out, n, b + 1, len - 1);
    }
}

static unsigned long syncsafe(const unsigned char *p)
{
    return (unsigned long)(p[0] & 127) << 21 | (unsigned long)(p[1] & 127) << 14 | (p[2] & 127) << 7 | (p[3] & 127);
}

/* Size of an ID3v2 tag at the start of f (0 if none); reads title, artist */
static long id3v2(FILE *f, char *artist, char *title)
{
    unsigned char h[10], fh[10], buf[512];
    long size, total, pos;
    int ver;
    rewind(f);
    if (fread(h, 1, 10, f) != 10 || memcmp(h, "ID3", 3)) return 0;
    ver = h[3];
    size = (long)syncsafe(h + 6);
    total = 10 + size + (h[5] & 0x10 ? 10 : 0);
    if (ver < 2 || ver > 4 || (ver < 4 && (h[5] & 0x80))) return total;
    pos = 10;
    if (h[5] & 0x40 && ver >= 3) {                  /* extended header */
        unsigned char e[4];
        if (fread(e, 1, 4, f) != 4) return total;
        pos += ver == 4 ? (long)syncsafe(e) : 4 + (long)be32(e);
        fseek(f, pos, SEEK_SET);
    }
    while (pos + (ver == 2 ? 6 : 10) <= 10 + size) {
        long fl;
        int hl = ver == 2 ? 6 : 10, want = 0;
        if (fread(fh, 1, (size_t)hl, f) != (size_t)hl || !fh[0]) break;
        if (ver == 2) {
            fl = (long)fh[3] << 16 | fh[4] << 8 | fh[5];
            if (!memcmp(fh, "TT2", 3)) want = 1; else if (!memcmp(fh, "TP1", 3)) want = 2;
        } else {
            fl = ver == 4 ? (long)syncsafe(fh + 4) : (long)be32(fh + 4);
            if (!memcmp(fh, "TIT2", 4)) want = 1; else if (!memcmp(fh, "TPE1", 4)) want = 2;
        }
        pos += hl;
        if (fl <= 0 || pos + fl > 10 + size) break;
        if (want) {
            size_t k = fl < (long)sizeof buf ? (size_t)fl : sizeof buf;
            if (fread(buf, 1, k, f) != k) break;
            id3_text(want == 1 ? title : artist, 200, buf, (int)k);
        }
        pos += fl;
        fseek(f, pos, SEEK_SET);
    }
    return total;
}

static int mp3_hdr(const unsigned char *h, int *sr, int *kbps, int *spf, int *len, int *mono, int *v1)
{
    static const unsigned short br[5][15] = {
        { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
        { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
        { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 },
        { 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
        { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 } };
    static const unsigned short rates[3] = { 44100, 48000, 32000 };
    int ver, lay, bi, si, pad;
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) return 0;
    ver = h[1] >> 3 & 3; lay = h[1] >> 1 & 3; bi = h[2] >> 4; si = h[2] >> 2 & 3; pad = h[2] >> 1 & 1;
    if (ver == 1 || lay == 0 || bi == 0 || bi == 15 || si == 3) return 0;
    *v1 = ver == 3;
    *kbps = br[*v1 ? 3 - lay : lay == 3 ? 3 : 4][bi];
    *sr = rates[si] >> (ver == 3 ? 0 : ver == 2 ? 1 : 2);
    *spf = lay == 3 ? 384 : (lay == 2 || *v1) ? 1152 : 576;
    *len = lay == 3 ? (12000 * *kbps / *sr + pad) * 4 : *spf / 8 * 1000 * *kbps / *sr + pad;
    *mono = h[3] >> 6 == 3;
    return 1;
}

static void probe_mp3(FILE *f, Info *in, long tag, char *artist, char *title)
{
    static unsigned char b[16384];
    unsigned char v1t[128];
    long fsize = file_size(f), n, i;
    int sr = 0, kbps = 0, spf = 0, len = 0, mono = 0, v1 = 0, has_v1 = 0, vbr = 0;
    unsigned long frames = 0;
    char rate[24];

    if (fsize >= 128 && !fseek(f, fsize - 128, SEEK_SET) && fread(v1t, 1, 128, f) == 128 &&
        !memcmp(v1t, "TAG", 3)) {
        has_v1 = 1;
        if (!*title) {
            int k;
            for (k = 32; k >= 3 && (v1t[k] == ' ' || !v1t[k]); k--) v1t[k] = 0;
            latin1_utf8(title, 200, v1t + 3, 30);
            for (k = 62; k >= 33 && (v1t[k] == ' ' || !v1t[k]); k--) v1t[k] = 0;
            if (!*artist) latin1_utf8(artist, 200, v1t + 33, 30);
        }
    }
    fseek(f, tag, SEEK_SET);
    n = (long)fread(b, 1, sizeof b, f);
    for (i = 0; i + 4 <= n; i++) {
        int s2, k2, p2, l2, m2, w2;
        if (!mp3_hdr(b + i, &sr, &kbps, &spf, &len, &mono, &v1)) continue;
        if (i + len + 4 > n || mp3_hdr(b + i + len, &s2, &k2, &p2, &l2, &m2, &w2)) break;
    }
    if (i + 4 > n) { copy(in->info, sizeof in->info, "MP3"); return; }
    {
        long x = i + 4 + (v1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
        if (x + 12 <= n && (!memcmp(b + x, "Xing", 4) || !memcmp(b + x, "Info", 4)) && (be32(b + x + 4) & 1)) {
            frames = be32(b + x + 8);
            vbr = !memcmp(b + x, "Xing", 4);
        } else if (i + 36 + 18 <= n && !memcmp(b + i + 36, "VBRI", 4)) {
            frames = be32(b + i + 36 + 14);
            vbr = 1;
        }
    }
    if (frames) in->dur = (long)((unsigned long long)frames * (unsigned)spf * 1000 / (unsigned)sr);
    else if (kbps) in->dur = (long)((fsize - tag - i - (has_v1 ? 128 : 0)) * 8LL / kbps);
    if (frames && in->dur > 0)              /* the header frame's rate is not the stream's */
        kbps = (int)((fsize - tag - i - (has_v1 ? 128 : 0)) * 8LL / in->dur);
    fmt_rate(rate, sizeof rate, sr);
    snprintf(in->info, sizeof in->info, "MP3 \xC2\xB7 %s \xC2\xB7 %s%d kbit/s \xC2\xB7 %s", rate,
             vbr ? "VBR ~" : "", kbps, mono ? "mono" : "stereo");
}

static void vorbis_comments(const unsigned char *p, long n, char *artist, char *title)
{
    unsigned long vl, cnt, i, l;
    if (n < 8) return;
    vl = le32(p);
    if (vl > (unsigned long)n - 8) return;
    p += 4 + vl; n -= 4 + (long)vl;
    cnt = le32(p); p += 4; n -= 4;
    for (i = 0; i < cnt && n >= 4; i++) {
        l = le32(p); p += 4; n -= 4;
        if (l > (unsigned long)n) return;
        if (l > 6 && !strncasecmp((const char *)p, "TITLE=", 6) && !*title)
            snprintf(title, 200, "%.*s", (int)(l - 6), (const char *)p + 6);
        else if (l > 7 && !strncasecmp((const char *)p, "ARTIST=", 7) && !*artist)
            snprintf(artist, 200, "%.*s", (int)(l - 7), (const char *)p + 7);
        p += l; n -= (long)l;
    }
}

static void probe_flac(FILE *f, Info *in, long off, char *artist, char *title)
{
    unsigned char h[4], s[34], *c;
    int last = 0;
    char rate[24];
    fseek(f, off + 4, SEEK_SET);
    while (!last && fread(h, 1, 4, f) == 4) {
        long len = (long)h[1] << 16 | h[2] << 8 | h[3];
        int type = h[0] & 127;
        last = h[0] & 128;
        if (type == 0 && len >= 34 && fread(s, 1, 34, f) == 34) {
            long sr = (long)s[10] << 12 | s[11] << 4 | s[12] >> 4;
            int ch = (s[12] >> 1 & 7) + 1, bps = ((s[12] & 1) << 4 | s[13] >> 4) + 1;
            unsigned long long tot = (unsigned long long)(s[13] & 15) << 32 | be32(s + 14);
            if (sr) in->dur = (long)(tot * 1000 / (unsigned long long)sr);
            fmt_rate(rate, sizeof rate, sr);
            snprintf(in->info, sizeof in->info, "FLAC \xC2\xB7 %s \xC2\xB7 %d bit \xC2\xB7 %s", rate, bps, chans(ch));
            fseek(f, len - 34, SEEK_CUR);
        } else if (type == 4 && len < (1L << 20) && (c = malloc((size_t)len))) {
            if (fread(c, 1, (size_t)len, f) == (size_t)len) vorbis_comments(c, len, artist, title);
            free(c);
        } else {
            fseek(f, len, SEEK_CUR);
        }
    }
}

static void probe_ogg(FILE *f, Info *in, char *artist, char *title)
{
    enum { CAP = 65536 };
    unsigned char *b = malloc(CAP), *pk = malloc(CAP);
    long n, pos = 0, pkn = 0, fsize = file_size(f), rate = 0;
    unsigned long serial = 0;
    int pkno = 0, first = 1, opus = 0, ch = 0, i;
    unsigned preskip = 0;
    unsigned long long gran = 0;
    char r[24];

    if (!b || !pk) goto out;
    rewind(f);
    n = (long)fread(b, 1, CAP, f);
    while (pos + 27 <= n && pkno < 2 && !memcmp(b + pos, "OggS", 4)) {
        int nseg = b[pos + 26];
        long d = pos + 27 + nseg;
        unsigned long ser = le32(b + pos + 14);
        if (d > n) break;
        if (first) { serial = ser; first = 0; }
        for (i = 0; i < nseg && pkno < 2; i++) {
            int l = b[pos + 27 + i];
            if (ser == serial) {
                if (d + l <= n && pkn + l <= CAP) memcpy(pk + pkn, b + d, (size_t)l);
                pkn += l;
                if (l < 255) {
                    if (pkn > CAP) pkn = CAP;
                    if (pkno == 0) {
                        if (pkn >= 30 && !memcmp(pk, "\x01vorbis", 7)) { ch = pk[11]; rate = (long)le32(pk + 12); }
                        else if (pkn >= 19 && !memcmp(pk, "OpusHead", 8)) { opus = 1; ch = pk[9]; preskip = le16(pk + 10); rate = 48000; }
                    } else if (!opus && pkn > 7 && !memcmp(pk, "\x03vorbis", 7)) {
                        vorbis_comments(pk + 7, pkn - 7, artist, title);
                    } else if (opus && pkn > 8 && !memcmp(pk, "OpusTags", 8)) {
                        vorbis_comments(pk + 8, pkn - 8, artist, title);
                    }
                    pkno++;
                    pkn = 0;
                }
            }
            d += l;
        }
        pos = d;
    }
    if (pkno == 1 && pkn > 8)               /* comments longer than we read */
        vorbis_comments(pk + (opus ? 8 : 7), (pkn > CAP ? CAP : pkn) - (opus ? 8 : 7), artist, title);
    if (!rate) goto out;
    /* duration: granule position of the stream's last page */
    fseek(f, fsize > CAP ? fsize - CAP : 0, SEEK_SET);
    n = (long)fread(b, 1, CAP, f);
    for (pos = 0; pos + 27 <= n; pos++) {
        if (b[pos] != 'O' || memcmp(b + pos, "OggS", 4) || le32(b + pos + 14) != serial) continue;
        if (le64(b + pos + 6) != ~0ULL) gran = le64(b + pos + 6);
    }
    if (opus) gran = gran > preskip ? gran - preskip : 0;
    in->dur = (long)(gran * 1000 / (unsigned long long)rate);
    if (opus) snprintf(in->info, sizeof in->info, "Opus \xC2\xB7 %s", chans(ch));
    else {
        fmt_rate(r, sizeof r, rate);
        snprintf(in->info, sizeof in->info, "Ogg Vorbis \xC2\xB7 %s \xC2\xB7 %s", r, chans(ch));
    }
out:
    free(b);
    free(pk);
}

static void probe_wav(FILE *f, Info *in, char *artist, char *title)
{
    unsigned char h[8], fmt[16], l[4096];
    unsigned long byterate = 0, data = 0;
    int ch = 0, bits = 0, tag = 0;
    long sr = 0, fsize = file_size(f), pos = 12;
    char r[24];
    while (pos + 8 <= fsize) {
        unsigned long cl;
        fseek(f, pos, SEEK_SET);
        if (fread(h, 1, 8, f) != 8) break;
        cl = le32(h + 4);
        if (!memcmp(h, "fmt ", 4) && cl >= 16 && fread(fmt, 1, 16, f) == 16) {
            tag = (int)le16(fmt); ch = (int)le16(fmt + 2); sr = (long)le32(fmt + 4);
            byterate = le32(fmt + 8); bits = (int)le16(fmt + 14);
        } else if (!memcmp(h, "data", 4)) {
            data = cl;
            if (data == 0xFFFFFFFFUL || pos + 8 + (long)data > fsize) data = (unsigned long)(fsize - pos - 8);
        } else if (!memcmp(h, "LIST", 4) && cl >= 4) {
            size_t k = cl < sizeof l ? cl : sizeof l, p = 4;
            if (fread(l, 1, k, f) == k && !memcmp(l, "INFO", 4)) {
                while (p + 8 <= k) {
                    size_t sl = le32(l + p + 4);
                    if (p + 8 + sl > k) break;
                    if (!memcmp(l + p, "INAM", 4)) latin1_utf8(title, 200, l + p + 8, (int)sl);
                    if (!memcmp(l + p, "IART", 4)) latin1_utf8(artist, 200, l + p + 8, (int)sl);
                    p += 8 + sl + (sl & 1);
                }
            }
        }
        pos += 8 + (long)cl + (long)(cl & 1);
    }
    if (byterate) in->dur = (long)((unsigned long long)data * 1000 / byterate);
    fmt_rate(r, sizeof r, sr);
    snprintf(in->info, sizeof in->info, "WAV%s \xC2\xB7 %s \xC2\xB7 %d bit \xC2\xB7 %s",
             tag == 1 || tag == 0xFFFE ? "" : tag == 3 ? " float" : tag == 2 || tag == 17 ? " ADPCM" :
             tag == 6 ? " A-law" : tag == 7 ? " \xC2\xB5-law" : "", r, bits, chans(ch));
}

static unsigned long vlq(const unsigned char **p, const unsigned char *e)
{
    unsigned long v = 0;
    int k;
    for (k = 0; k < 4 && *p < e; k++) {
        unsigned char c = *(*p)++;
        v = v << 7 | (c & 127);
        if (!(c & 128)) break;
    }
    return v;
}

static void probe_midi(FILE *f, Info *in, char *title)
{
    enum { MAXT = 2048 };
    long fsize = file_size(f), off;
    unsigned char *b;
    const unsigned char *p, *e;
    unsigned long tick_t[MAXT], tempo_t[MAXT], maxtick = 0;
    int nt = 0, ntrk, fmtno, div, t, i, j;

    if (fsize < 14 || fsize > (8L << 20) || !(b = malloc((size_t)fsize))) return;
    rewind(f);
    if (fread(b, 1, (size_t)fsize, f) != (size_t)fsize) { free(b); return; }
    for (off = 0; off < 64 && off + 14 <= fsize && memcmp(b + off, "MThd", 4); off++) ;
    if (off + 14 > fsize || memcmp(b + off, "MThd", 4)) { free(b); return; }
    fmtno = (int)(b[off + 8] << 8 | b[off + 9]);
    ntrk = (int)(b[off + 10] << 8 | b[off + 11]);
    div = (int)(b[off + 12] << 8 | b[off + 13]);
    p = b + off + 8 + be32(b + off + 4);
    e = b + fsize;
    for (t = 0; t < ntrk && p + 8 <= e; ) {
        unsigned long len = be32(p + 4), tick = 0;
        const unsigned char *q = p + 8, *end = len > (unsigned long)(e - q) ? e : q + len;
        int rs = 0;
        if (memcmp(p, "MTrk", 4)) { p = end; continue; }
        while (q < end) {
            int st;
            tick += vlq(&q, end);
            if (q >= end) break;
            if (*q & 0x80) { st = *q++; if (st < 0xF0) rs = st; }
            else if (rs) st = rs;
            else break;
            if (st == 0xFF) {
                int type;
                unsigned long l;
                if (q >= end) break;
                type = *q++;
                l = vlq(&q, end);
                if (l > (unsigned long)(end - q)) break;
                if (type == 0x51 && l == 3 && nt < MAXT) {
                    tick_t[nt] = tick;
                    tempo_t[nt++] = (unsigned long)q[0] << 16 | q[1] << 8 | q[2];
                } else if (type == 0x03 && t == 0 && !*title && l) {
                    latin1_utf8(title, 200, q, (int)(l < 120 ? l : 120));
                } else if (type == 0x2F) {
                    q += l;
                    break;
                }
                q += l;
            } else if (st == 0xF0 || st == 0xF7) {
                unsigned long l = vlq(&q, end);
                if (l > (unsigned long)(end - q)) break;
                q += l;
            } else {
                q += (st & 0xF0) == 0xC0 || (st & 0xF0) == 0xD0 ? 1 : 2;
            }
        }
        if (tick > maxtick) maxtick = tick;
        p = end;
        t++;
    }
    free(b);
    if (div & 0x8000) {
        long tps = (long)(-(signed char)(div >> 8)) * (div & 255);
        if (tps > 0) in->dur = (long)((unsigned long long)maxtick * 1000 / (unsigned long)tps);
    } else if (div) {
        unsigned long long us = 0;
        unsigned long last = 0, tempo = 500000;
        for (i = 1; i < nt; i++)                    /* stable sort by tick */
            for (j = i; j > 0 && tick_t[j - 1] > tick_t[j]; j--) {
                unsigned long a = tick_t[j], c = tempo_t[j];
                tick_t[j] = tick_t[j - 1]; tempo_t[j] = tempo_t[j - 1];
                tick_t[j - 1] = a; tempo_t[j - 1] = c;
            }
        for (i = 0; i < nt && tick_t[i] <= maxtick; i++) {
            us += (unsigned long long)(tick_t[i] - last) * tempo / (unsigned)div;
            last = tick_t[i];
            tempo = tempo_t[i];
        }
        us += (unsigned long long)(maxtick - last) * tempo / (unsigned)div;
        in->dur = (long)(us / 1000);
    }
    snprintf(in->info, sizeof in->info, "MIDI \xC2\xB7 format %d \xC2\xB7 %d track%s", fmtno, ntrk, ntrk == 1 ? "" : "s");
}

static void probe(const char *path, Info *in)
{
    FILE *f = fopen(path, "rb");
    unsigned char h[12];
    char artist[208] = "", title[208] = "";
    long tag;
    int sr, kb, spf, len, mono, v1;

    memset(in, 0, sizeof *in);
    if (!f) return;
    if (fread(h, 1, 12, f) != 12) { fclose(f); return; }
    if (!memcmp(h, "ID3", 3)) {
        tag = id3v2(f, artist, title);
        fseek(f, tag, SEEK_SET);
        if (fread(h, 1, 4, f) == 4 && !memcmp(h, "fLaC", 4)) probe_flac(f, in, tag, artist, title);
        else probe_mp3(f, in, tag, artist, title);
    }
    else if (!memcmp(h, "fLaC", 4)) probe_flac(f, in, 0, artist, title);
    else if (!memcmp(h, "OggS", 4)) probe_ogg(f, in, artist, title);
    else if (!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4)) probe_wav(f, in, artist, title);
    else if (!memcmp(h, "MThd", 4) || (!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "RMID", 4))) probe_midi(f, in, title);
    else if (mp3_hdr(h, &sr, &kb, &spf, &len, &mono, &v1) || ext_ok(path)) probe_mp3(f, in, 0, artist, title);
    fclose(f);
    set_title(in, trim(artist), trim(title));
}

/* ------------------------------------------------------------------------- */
/* The player process                                                        */
/* ------------------------------------------------------------------------- */

/* Volume as the players compute it: 100% less `steps` times 3 dB */
static int steps_pct(int steps)
{
    long g = 32768;
    int i;
    if (steps >= 17) return 0;
    for (i = 0; i < steps; i++) g = g * 23198 / 32768;
    return (int)((g * 100 + 16384) / 32768);
}

static int pct_steps(int pct)
{
    int s, best = 17;
    if (pct <= 0) return 17;
    for (s = 0; s < 17; s++)
        if (abs(steps_pct(s) - pct) < abs(steps_pct(best) - pct)) best = s;
    return best;
}

static long elapsed(void)
{
    long long e;
    if (!t_start) return 0;
    if (pos_ms >= 0) {          /* what the player reports, moved on between reports */
        e = pos_ms;
        if (!paused) {
            long long d = now_ms() - pos_at;
            e += d < 600 ? d : 600;
        }
        if (info.dur > 0 && e > info.dur) e = info.dur;
        return (long)e;
    }
    e = (paused ? t_paused_at : now_ms()) - t_start - t_paused_total;
    if (e < 0) e = 0;
    if (looping && info.dur > 0) e %= info.dur;
    return (long)e;
}

static void set_window_title(void)
{
    char t[600];
    if (player && cur >= 0) {
        const char *s = info.title[0] ? info.title : tr[cur].path + tr[cur].name_off;
        int n = info.title[0] ? (int)strlen(s) : tr[cur].name_len;
        snprintf(t, sizeof t, "%.*s \xE2\x80\x94 " XP_NAME, n, s);
    } else {
        copy(t, sizeof t, XP_NAME);
    }
    XChangeProperty(dpy, win, a_net_wm_name, a_utf8, 8, PropModeReplace,
                    (const unsigned char *)t, (int)strlen(t));
}

static void handle_player_line(char *l)
{
    char *v, *p;
    if (!*l) return;
    if ((v = strstr(l, ": time ")) && isdigit((unsigned char)v[7])) {     /* -t */
        char *e;
        long sec = strtol(v + 7, &e, 10);
        pos_ms = sec * 1000 + (*e == '.' && isdigit((unsigned char)e[1]) ? (e[1] - '0') * 100 : 0);
        pos_at = now_ms();
        need_draw = 1;
        return;
    }
    if (!strncmp(l, "usage:", 6)) { saw_usage = 1; return; }
    if ((v = strstr(l, ": volume "))) {     /* keep in step, e.g. with tinyctl.sh */
        if (!muted_start) {
            muted = strstr(v, "(muted)") != NULL;
            vol_steps = v[9] == '<' ? 16 : pct_steps(atoi(v + 9));
            need_draw = 1;
        }
        return;
    }
    /* Other lines are for people and may change (tinyplay's README): format
       information, the sound output tried, errors. Kept, and shown only if
       the player fails. */
    if (cur >= 0 && (p = strstr(l, tr[cur].path))) {     /* shorten the path */
        size_t pl = strlen(tr[cur].path);
        const char *b = tr[cur].path + tr[cur].name_off;
        memmove(p + strlen(b), p + pl, strlen(p + pl) + 1);
        memcpy(p, b, strlen(b));
    }
    copy(plast, sizeof plast, l);
}

static void read_player(int all)
{
    ssize_t r;
    do {
        char *nl;
        if (player_fd < 0) return;
        r = read(player_fd, perr + perr_n, sizeof perr - 1 - (size_t)perr_n);
        if (r > 0) perr_n += (int)r;
        perr[perr_n] = '\0';
        while ((nl = strchr(perr, '\n'))) {
            *nl = '\0';
            handle_player_line(perr);
            perr_n -= (int)(nl + 1 - perr);
            memmove(perr, nl + 1, (size_t)perr_n + 1);
        }
        if (perr_n == (int)sizeof perr - 1) { handle_player_line(perr); perr_n = 0; }
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {
            if (perr_n) { handle_player_line(perr); perr_n = 0; }
            close(player_fd);
            player_fd = -1;
            return;
        }
    } while (all && r > 0);
}

/* Stop the player and wait for it, so the sound device is free again */
static void stop_player(void)
{
    if (player > 0) {
        int i, st;
        kill(player, SIGTERM);
        kill(player, SIGCONT);              /* a paused player must go on to end */
        for (i = 0; i < 100 && waitpid(player, &st, WNOHANG) != player; i++) sleep_ms(10);
        if (i == 100) { kill(player, SIGKILL); waitpid(player, &st, 0); }
    }
    player = 0;
    if (player_fd >= 0) { close(player_fd); player_fd = -1; }
    perr_n = 0;
    paused = 0;
    t_start = 0;
    sigq_n = 0;
    need_draw = 1;
}

static void hist_push(int i)
{
    if (nhist && hist[nhist - 1] == i) return;
    if (nhist == (int)(sizeof hist / sizeof *hist)) memmove(hist, hist + 1, --nhist * sizeof *hist);
    hist[nhist++] = i;
}

static void ensure_visible(int i);

/* Start track i; at start_ms into it if that is above 0 (tinyplay -s) */
static void play_at(int i, int push, long start_ms)
{
    int pfd[2];
    char vol[8], startpos[24], *argv[16];
    int a = 0, pct;
    pid_t parent = getpid();

    stop_player();
    if (i < 0 || i >= ntr) { cur = -1; set_window_title(); return; }
    if (sel == cur || cur < 0) { sel = i; ensure_visible(i); }   /* selection follows */
    cur = i;
    next_after = i + 1;
    tr[i].played = 1;
    if (push) hist_push(i);
    probe(tr[i].path, &info);
    looping = cfg.repeat == REP_ONE;
    pct = steps_pct(vol_steps) ? steps_pct(vol_steps) : vol_steps < 17;
    /* -m starts muted at the volume set, so unmuting is one signal; a player
       without -m starts at -v 0 and climbs back when unmuted */
    muted_start = muted && old_engine;
    snprintf(vol, sizeof vol, "%d", muted_start ? 0 : pct);
    argv[a++] = cfg.engine;
    argv[a++] = "-v";
    argv[a++] = vol;
    if (!old_engine) {
        if (muted) argv[a++] = "-m";
        argv[a++] = "-t";                   /* report the position */
    }
    seek_used = start_ms > 0 && !no_seek;
    if (seek_used) {
        snprintf(startpos, sizeof startpos, "%ld.%ld", start_ms / 1000, start_ms % 1000 / 100);
        argv[a++] = "-s";
        argv[a++] = startpos;
    } else {
        start_ms = 0;
    }
    if (cfg.backend[0]) { argv[a++] = "-b"; argv[a++] = cfg.backend; }
    if (looping) { argv[a++] = "-r"; argv[a++] = "-1"; }
    argv[a++] = tr[i].path;
    argv[a] = NULL;

    if (pipe(pfd)) { msg(1, "pipe: %s", strerror(errno)); return; }
    player = fork();
    if (player < 0) {
        msg(1, "fork: %s", strerror(errno));
        player = 0;
        close(pfd[0]); close(pfd[1]);
        return;
    }
    if (!player) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);           /* ignored here, not in the player */
#ifdef PR_SET_PDEATHSIG
        prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        if (getppid() != parent) _exit(1);  /* we died before prctl() took */
        dup2(pfd[1], 2);
        close(pfd[0]);
        close(pfd[1]);
        execvp(argv[0], argv);
        fprintf(stderr, "cannot run %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    close(pfd[1]);
    player_fd = pfd[0];
    fcntl(player_fd, F_SETFL, O_NONBLOCK);
    fcntl(player_fd, F_SETFD, FD_CLOEXEC);
    paused = 0;
    t_launch = now_ms();
    t_start = t_launch - start_ms;          /* the time counted here, without -t */
    t_paused_total = 0;
    pos_ms = start_ms ? start_ms : -1;      /* until the player reports */
    pos_at = t_launch;
    saw_usage = 0;
    plast[0] = '\0';
    set_window_title();
    need_draw = 1;
}

static void play(int i, int push)
{
    play_at(i, push, 0);
}

static void pause_toggle(void)
{
    if (!player) return;
    if (paused) {
        kill(player, SIGCONT);
        paused = 0;
        pos_at = now_ms();
        t_paused_total += now_ms() - t_paused_at;
    } else {
        if (pos_ms >= 0) { pos_ms = elapsed(); pos_at = now_ms(); }
        kill(player, SIGSTOP);
        paused = 1;
        t_paused_at = now_ms();
    }
    t_own_action = now_ms();
    need_draw = 1;
}

/* Paused (stopped) by someone else, e.g. tinyctl.sh? */
static void sync_paused(void)
{
    char path[64], b[256], *p;
    FILE *f;
    int stopped;
    if (!player || now_ms() - t_own_action < 400) return;
    snprintf(path, sizeof path, "/proc/%d/stat", (int)player);
    if (!(f = fopen(path, "r"))) return;
    p = fgets(b, sizeof b, f) ? strrchr(b, ')') : NULL;
    fclose(f);
    if (!p || p[1] != ' ') return;
    stopped = p[2] == 'T' || p[2] == 't';
    if (stopped != paused) {
        if (stopped && pos_ms >= 0) pos_ms = elapsed();
        pos_at = now_ms();
        paused = stopped;
        if (paused) t_paused_at = now_ms();
        else t_paused_total += now_ms() - t_paused_at;
        need_draw = 1;
    }
}

/* Volume signals go one at a time, 30 ms apart: two of the same signal
   arriving before the player runs would count as one. */
static void queue_sig(char s, int n)
{
    while (n-- > 0 && sigq_n < (int)sizeof sigq) sigq[sigq_n++] = s;
}

static void flush_sigq(void)
{
    if (!sigq_n || !player || paused || now_ms() < sigq_next) return;
    kill(player, sigq[0] == 'u' ? SIGUSR1 : sigq[0] == 'd' ? SIGUSR2 : SIGURG);
    memmove(sigq, sigq + 1, (size_t)--sigq_n);
    sigq_next = now_ms() + 30;
}

static void volume(int d)       /* +1 louder, -1 softer */
{
    int ns = clampi(vol_steps - d, 0, 17);
    if (player) {
        if (muted_start) {      /* it started at -v 0: climb from silence */
            queue_sig('u', 17 - ns);
            muted_start = 0;
        } else {
            queue_sig(d > 0 ? 'u' : 'd', 1);   /* also ends a mute */
        }
    }
    vol_steps = ns;
    muted = 0;
    need_draw = 1;
}

static void mute_toggle(void)
{
    if (player) {
        if (muted && muted_start) { queue_sig('u', 17 - vol_steps); muted_start = 0; }
        else queue_sig('m', 1);
    }
    muted = !muted;
    need_draw = 1;
}

/* Jump in the track playing: the player starts again there (tinyplay -s) */
static int can_seek(void)
{
    return player && cur >= 0 && info.dur > 0 && !no_seek;
}

static void seek_to(long ms)
{
    int was_paused = paused;
    if (!player || cur < 0) return;
    if (no_seek) { msg(0, "This tinyplay cannot start partway into a file (no -s)"); return; }
    if (info.dur <= 0) { msg(0, "The length of this track is not known"); return; }
    ms = clampi((int)ms, 0, (int)info.dur);
    play_at(cur, 0, ms);
    if (was_paused && player) {             /* stay paused where it was put */
        kill(player, SIGSTOP);
        paused = 1;
        t_paused_at = now_ms();
        t_own_action = t_paused_at;
    }
}

/* ------------------------------------------------------------------------- */
/* Going from track to track                                                 */
/* ------------------------------------------------------------------------- */

static int pick_shuffled(int wrap)
{
    int i, left = 0, k;
    for (i = 0; i < ntr; i++) left += !tr[i].played && i != cur;
    if (!left) {
        if (!wrap) return -1;
        for (i = 0; i < ntr; i++) tr[i].played = i == cur;
        left = ntr - (cur >= 0);
        if (!left) return cur;
    }
    k = rand() % left;
    for (i = 0; i < ntr; i++)
        if (!tr[i].played && i != cur && !k--) return i;
    return -1;
}

/* manual: n / Next pressed (wraps at the end); otherwise the track ended */
static void next(int manual)
{
    int n;
    if (!ntr) { stop_player(); return; }
    if (!manual && cfg.repeat == REP_ONE && cur >= 0) { play(cur, 0); return; }
    if (cfg.shuffle) n = pick_shuffled(manual || cfg.repeat != REP_OFF);
    else {
        n = cur >= 0 ? cur + 1 : next_after;
        if (n >= ntr) n = manual || cfg.repeat != REP_OFF ? 0 : -1;
    }
    if (n < 0) {
        stop_player();
        msg(0, "End of playlist");
        set_window_title();
        return;
    }
    play(n, 1);
}

static void prev(void)
{
    int p;
    if (!ntr) return;
    if (player && cur >= 0 && elapsed() > 3000) { play(cur, 0); return; }
    if (cfg.shuffle && nhist > 1) {
        nhist--;
        play(hist[nhist - 1], 0);
        return;
    }
    p = cur >= 0 ? cur - 1 : next_after - 1;
    if (p < 0) p = ntr - 1;
    play(p, 1);
}

static void player_ended(int st)
{
    int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    /* ended by a signal from outside (tinyctl.sh stop, kill): our own stops
       never come here, stop_player() waits for them itself. A player that
       stops on SIGTERM ends by that signal, or with status 128 + signal. */
    int outside = (WIFSIGNALED(st) && (WTERMSIG(st) == SIGTERM || WTERMSIG(st) == SIGINT ||
                                       WTERMSIG(st) == SIGHUP || WTERMSIG(st) == SIGKILL)) ||
                  (WIFEXITED(st) && (WEXITSTATUS(st) == 128 + SIGTERM || WEXITSTATUS(st) == 128 + SIGINT));
    long long ran = now_ms() - t_launch;
    read_player(1);
    if (player_fd >= 0) { close(player_fd); player_fd = -1; }
    player = 0;
    t_start = 0;
    pos_ms = -1;
    need_draw = 1;
    if (outside) {
        msg(0, "Stopped from outside");
        fails = 0;
        set_window_title();
        return;
    }
    if (seek_used && saw_usage && WIFEXITED(st) && WEXITSTATUS(st) == 2 && ran < 3000) {
        no_seek = 1;        /* a tinyplay without -s: jumping is off */
        msg(1, "This tinyplay cannot start partway into a file (no -s): jumping is off");
        if (cur >= 0) play(cur, 0);
        return;
    }
    if (!old_engine && saw_usage && WIFEXITED(st) && WEXITSTATUS(st) == 2 && ran < 3000) {
        old_engine = 1;     /* a tinyplay without -m and -t: play it without them */
        no_seek = 1;
        msg(0, "This tinyplay has no -m / -t: the time shown is counted here");
        if (cur >= 0) play(cur, 0);
        return;
    }
    if (!ok) {
        if (plast[0]) msg(1, "%s", plast);
        else if (WIFEXITED(st)) msg(1, "Player ended with status %d", WEXITSTATUS(st));
        else msg(1, "Player ended by signal %d", WTERMSIG(st));
        if (++fails >= ntr || fails >= 10) {
            char last[sizeof msg_text];
            copy(last, sizeof last, msg_text);
            msg(1, "Stopped after %d track%s in a row did not play: %s", fails, fails == 1 ? "" : "s", last);
            fails = 0;
            set_window_title();
            return;
        }
    } else {
        fails = 0;
    }
    next(0);
}

/* ------------------------------------------------------------------------- */
/* File dialog, in a child process so that playback goes on                  */
/* ------------------------------------------------------------------------- */

enum { DLG_FILE, DLG_DIR, DLG_LOAD };
static const xbf_font *ui_font;
static int ui_scale;

static void open_dialog(int kind)
{
    int pfd[2];
    char filter[300];
    pid_t parent = getpid();
    if (dlg_pid) { msg(0, "The file dialog is open already"); return; }
    if (pipe(pfd)) return;
    if (kind == DLG_FILE) snprintf(filter, sizeof filter, "%s,.m3u,.m3u8", cfg.extensions);
    else copy(filter, sizeof filter, ".m3u,.m3u8");
    dlg_pid = fork();
    if (dlg_pid < 0) { dlg_pid = 0; close(pfd[0]); close(pfd[1]); return; }
    if (!dlg_pid) {
        char *r;
        close(pfd[0]);
        close(ConnectionNumber(dpy));       /* the dialog makes its own */
        if (player_fd >= 0) close(player_fd);
#ifdef PR_SET_PDEATHSIG
        prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
        if (getppid() != parent) _exit(1);  /* we died before prctl() took */
        signal(SIGTERM, SIG_DFL);
        x11_filechooser_font(ui_font, ui_scale);
        r = x11_filechooser(last_dir[0] ? last_dir : NULL,
                            kind == DLG_DIR ? XP_NAME " - add folder" : kind == DLG_LOAD ? XP_NAME " - load playlist" : XP_NAME " - add file",
                            kind == DLG_DIR ? "Choose a folder to add (with its subfolders)" :
                            kind == DLG_LOAD ? "Choose a playlist to add" : "Choose a file to add",
                            kind == DLG_DIR ? NULL : filter, kind == DLG_DIR ? FC_MODE_DIR : FC_MODE_FILE, NULL);
        if (r && write(pfd[1], r, strlen(r)) < 0) _exit(1);
        _exit(0);
    }
    close(pfd[1]);
    dlg_fd = pfd[0];
    fcntl(dlg_fd, F_SETFD, FD_CLOEXEC);
    dlg_kind = kind;
    dlg_n = 0;
}

static void read_dialog(void)
{
    ssize_t r = read(dlg_fd, dlg_buf + dlg_n, sizeof dlg_buf - 1 - (size_t)dlg_n);
    int before = ntr, added;
    char *slash;
    if (r > 0) { dlg_n += (int)r; return; }
    if (r < 0 && errno == EINTR) return;
    close(dlg_fd);
    dlg_fd = -1;
    if (!dlg_n) return;
    dlg_buf[dlg_n] = '\0';
    copy(last_dir, sizeof last_dir, dlg_buf);
    if (dlg_kind != DLG_DIR && (slash = strrchr(last_dir, '/'))) *slash = '\0';
    if (dlg_kind == DLG_DIR) {
        /* keep the folder above, so the next dialog shows its neighbours */
        if ((slash = strrchr(last_dir, '/')) && slash != last_dir) *slash = '\0';
    }
    scan_next = 0;
    added = add_path(dlg_buf, 1, 0);
    msg(0, "Added %d track%s from %s", added, added == 1 ? "" : "s", base_name(dlg_buf));
    if (added && !player && before == 0) play(0, 1);
}

/* ------------------------------------------------------------------------- */
/* XDND (drop target side, protocol version 5) - from xpmdnd                 */
/* ------------------------------------------------------------------------- */

typedef struct {
    Atom XdndAware, XdndEnter, XdndPosition, XdndStatus, XdndLeave, XdndDrop,
         XdndFinished, XdndSelection, XdndActionCopy, XdndTypeList,
         uri_list, dnd_prop;
    Window source;      /* the drag source window, from XdndEnter */
    int    version;
    int    active;      /* a drag is over the window */
    int    acceptable;  /* source offers text/uri-list */
    int    waiting;     /* drop happened, waiting for SelectionNotify */
    int    x, y;        /* last pointer position, window coordinates */
} Dnd;
static Dnd dnd;

static void dnd_init(void)
{
    Atom version = 5;
    dnd.XdndAware      = XInternAtom(dpy, "XdndAware", False);
    dnd.XdndEnter      = XInternAtom(dpy, "XdndEnter", False);
    dnd.XdndPosition   = XInternAtom(dpy, "XdndPosition", False);
    dnd.XdndStatus     = XInternAtom(dpy, "XdndStatus", False);
    dnd.XdndLeave      = XInternAtom(dpy, "XdndLeave", False);
    dnd.XdndDrop       = XInternAtom(dpy, "XdndDrop", False);
    dnd.XdndFinished   = XInternAtom(dpy, "XdndFinished", False);
    dnd.XdndSelection  = XInternAtom(dpy, "XdndSelection", False);
    dnd.XdndActionCopy = XInternAtom(dpy, "XdndActionCopy", False);
    dnd.XdndTypeList   = XInternAtom(dpy, "XdndTypeList", False);
    dnd.uri_list       = XInternAtom(dpy, "text/uri-list", False);
    dnd.dnd_prop       = XInternAtom(dpy, "XDND_DATA", False);
    XChangeProperty(dpy, win, dnd.XdndAware, XA_ATOM, 32, PropModeReplace, (unsigned char *)&version, 1);
}

static void dnd_send(Atom type, long l1, long l2, long l3, long l4)
{
    XEvent ev;
    if (dnd.source == None) return;
    memset(&ev, 0, sizeof ev);
    ev.xclient.type         = ClientMessage;
    ev.xclient.display      = dpy;
    ev.xclient.window       = dnd.source;          /* the SOURCE, not our window */
    ev.xclient.message_type = type;
    ev.xclient.format       = 32;
    ev.xclient.data.l[0]    = (long)win;
    ev.xclient.data.l[1]    = l1;
    ev.xclient.data.l[2]    = l2;
    ev.xclient.data.l[3]    = l3;
    ev.xclient.data.l[4]    = l4;
    XSendEvent(dpy, dnd.source, False, NoEventMask, &ev);
    XFlush(dpy);
}

/* Every drop must end with exactly one XdndFinished, accepted or not -
 * otherwise the file manager keeps its drag icon on screen. */
static void dnd_finish(int accepted)
{
    dnd_send(dnd.XdndFinished, accepted ? 1 : 0, accepted ? (long)dnd.XdndActionCopy : (long)None, 0, 0);
    dnd.source = None;
    dnd.active = dnd.waiting = dnd.acceptable = 0;
    need_draw = 1;
}

static void dnd_enter(const XClientMessageEvent *m)
{
    dnd.source     = (Window)m->data.l[0];
    dnd.version    = (int)((unsigned long)m->data.l[1] >> 24);
    dnd.active     = 1;
    dnd.waiting    = 0;
    dnd.acceptable = 0;
    if (m->data.l[1] & 1) {                  /* more than 3 types: read XdndTypeList */
        Atom type; int fmt; unsigned long n = 0, after, i; unsigned char *data = NULL;
        if (XGetWindowProperty(dpy, dnd.source, dnd.XdndTypeList, 0, 1024, False, XA_ATOM,
                               &type, &fmt, &n, &after, &data) == Success && data) {
            Atom *t = (Atom *)(void *)data;
            for (i = 0; i < n; i++) if (t[i] == dnd.uri_list) dnd.acceptable = 1;
            XFree(data);
        }
    } else {
        int i;
        for (i = 2; i <= 4; i++) if ((Atom)m->data.l[i] == dnd.uri_list) dnd.acceptable = 1;
    }
}

static void dnd_position(const XClientMessageEvent *m)
{
    int rx = (int)(((unsigned long)m->data.l[2] >> 16) & 0xFFFF), ry = (int)(m->data.l[2] & 0xFFFF);
    int wx = 0, wy = 0;
    Window child;
    if ((Window)m->data.l[0] != dnd.source) {   /* position without enter: be tolerant */
        dnd.source = (Window)m->data.l[0];
        dnd.active = 1;
    }
    XTranslateCoordinates(dpy, RootWindow(dpy, scr), win, rx, ry, &wx, &wy, &child);
    if (wx != dnd.x || wy != dnd.y) need_draw = 1;
    dnd.x = wx;
    dnd.y = wy;
    /* bit0 = accept; empty rectangle => keep sending positions */
    dnd_send(dnd.XdndStatus, dnd.acceptable ? 1 : 0, 0, 0, dnd.acceptable ? (long)dnd.XdndActionCopy : (long)None);
}

static void dnd_drop(const XClientMessageEvent *m)
{
    Time t;
    if ((Window)m->data.l[0] != dnd.source) dnd.source = (Window)m->data.l[0];
    if (!dnd.acceptable) { dnd_finish(0); msg(1, "Drop refused: no file list offered"); return; }
    t = dnd.version >= 1 ? (Time)m->data.l[2] : CurrentTime;
    dnd.waiting = 1;
    XConvertSelection(dpy, dnd.XdndSelection, dnd.uri_list, dnd.dnd_prop, win, t);
}

static int drop_row(int y);

static void dnd_selection(const XSelectionEvent *se)
{
    int added = 0, tried = 0, before = ntr, at;
    if (!dnd.waiting) return;
    at = drop_row(dnd.y);
    scan_next = 0;
    if (se->property != None) {
        Atom type; int fmt; unsigned long n = 0, after; unsigned char *data = NULL;
        if (XGetWindowProperty(dpy, win, se->property, 0, 1L << 22, True, AnyPropertyType,
                               &type, &fmt, &n, &after, &data) == Success && data) {
            char *save = NULL, *line;
            for (line = strtok_r((char *)data, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
                const char *p;
                char *path;
                if (*line == '#') continue;                     /* uri-list comment */
                if (strncmp(line, "file:", 5) != 0) { msg(1, "Skipped non-local URI %s", line); continue; }
                p = line + 5;
                if (p[0] == '/' && p[1] == '/') {               /* file://host/path */
                    p += 2;
                    while (*p && *p != '/') p++;
                }
                if (!(path = uri_decode(p))) continue;
                tried++;
                added += add_path(path, 1, 0);
                free(path);
            }
            XFree(data);
        }
    }
    if (added && at < before) rotate_in(before, at);
    if (added) msg(0, "Added %d track%s", added, added == 1 ? "" : "s");
    else if (!tried) msg(1, "Drop contained no local files");
    else msg(1, "No playable files in the drop");
    if (added && !player && before == 0) play(0, 1);
    dnd_finish(added > 0);
}

static int x_error(Display *d, XErrorEvent *e)
{
    /* e.g. BadWindow when a drag source vanished - not fatal for us */
    char m[128];
    XGetErrorText(d, e->error_code, m, sizeof m);
    fprintf(stderr, XP_NAME ": X error ignored: %s (request %d)\n", m, e->request_code);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Layout and drawing                                                        */
/* ------------------------------------------------------------------------- */

enum { B_PREV, B_PLAY, B_PAUSE, B_STOP, B_NEXT, B_VDN, B_VUP, B_MUTE,
       B_SHUF, B_REP, B_ADD, B_DIR, B_LOAD, B_SAVE, B_DEL, B_CLR, B_MINI, NB };
static const char *const tip[NB] = {
    "Back: start of track, or the one before (b, Left)", "Play the selected track (Enter)",
    "Pause / go on (Space)", "Stop (s)", "Next track (n, Right)",
    "Softer, 3 dB (-)", "Louder, 3 dB (+)", "Mute on/off (m)",
    "Shuffle on/off (z)", "Repeat: off / all / one (r)",
    "Add files (a)", "Add a folder with its subfolders (f)", "Add a playlist, .m3u (o)",
    "Save the playlist as .m3u (w)", "Remove the selected track (Delete)",
    "Clear the playlist (Shift+Delete)", "Compact window: controls only (c)" };
static const char *const rep_label[3] = { "No repeat", "Repeat all", "Repeat one" };
static struct { int x, y, w, h; } bt[NB];
static int U, A, PAD;                   /* line height, ascent, padding */
static int panel_h, list_y, list_h, row_h, rows, status_y, status_h, sb_w;
static int prog_x, prog_y, prog_w, prog_h;
static int hover = -1, hover_row = -1, sb_drag, compact, full_h, show_help;
static int hover_bar, seek_drag, seek_track;   /* progress bar: pointer over it, dragging */
static long seek_preview;                      /* where a drag would jump to (ms) */
static int mb_active;                   /* minibuffer: "Save playlist as" */
static char mb[PATH_MAX];
static long long last_click;
static int last_click_row = -1;

static const char *btn_text(int b)
{
    switch (b) {
    case B_SHUF: return "Shuffle";
    case B_REP: return rep_label[cfg.repeat];
    case B_ADD: return "Add";
    case B_DIR: return "Folder";
    case B_LOAD: return "Load";
    case B_SAVE: return "Save";
    case B_DEL: return "Remove";
    case B_CLR: return "Clear";
    case B_MINI: return compact ? "Full" : "Mini";
    }
    return NULL;
}

static void layout(void)
{
    int x, y, b, bh = U + PAD, iw = bh * 4 / 3, gap = PAD > 2 ? PAD / 2 : 1;
    y = PAD + 2 * U + PAD / 2;              /* title, info */
    prog_h = U / 2 > 4 ? U / 2 : 4;
    prog_y = y + (U - prog_h) / 2;
    prog_x = PAD + xbf_text_width(tx, "00:00") + PAD;
    prog_w = win_w - 2 * prog_x;
    if (prog_w < 20) prog_w = 20;
    y += U + PAD;
    x = PAD;
    for (b = 0; b < NB; b++) {
        int w = btn_text(b) ? xbf_text_width(tx, btn_text(b)) + 2 * PAD : iw;
        if (b == B_REP) {               /* as wide as its widest label */
            int k, m = 0;
            for (k = 0; k < 3; k++) if (xbf_text_width(tx, rep_label[k]) > m) m = xbf_text_width(tx, rep_label[k]);
            w = m + 2 * PAD;
        }
        if (b == B_VDN || b == B_SHUF) x += PAD;                    /* groups */
        if ((x + w > win_w - PAD || b == B_ADD) && x > PAD) { x = PAD; y += bh + gap; }
        bt[b].x = x; bt[b].y = y; bt[b].w = w; bt[b].h = bh;
        x += w + gap;
    }
    panel_h = y + bh + PAD;
    status_h = U + PAD;
    status_y = win_h - status_h;
    list_y = panel_h + 1;
    list_h = status_y - list_y;
    if (list_h < 0) list_h = 0;
    row_h = U + 2;
    rows = list_h / row_h;
    sb_w = U / 2 > 6 ? U / 2 : 6;
    if (top > ntr - rows) top = ntr - rows;
    if (top < 0) top = 0;
}

static void ensure_visible(int i)
{
    if (i < top) top = i;
    if (rows > 0 && i >= top + rows) top = i - rows + 1;
    if (top < 0) top = 0;
}

static void fill(int c, int x, int y, int w, int h)
{
    XSetForeground(dpy, gc, col[c]);
    XFillRectangle(dpy, back, gc, x, y, (unsigned)(w > 0 ? w : 0), (unsigned)(h > 0 ? h : 0));
}

static void frame(int c, int x, int y, int w, int h)
{
    XSetForeground(dpy, gc, col[c]);
    XDrawRectangle(dpy, back, gc, x, y, (unsigned)(w - 1), (unsigned)(h - 1));
}

static void fmt_time(char *o, size_t n, long ms)
{
    long s = ms / 1000;
    if (s >= 3600) snprintf(o, n, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
    else snprintf(o, n, "%ld:%02ld", s / 60, s % 60);
}

static void poly(XPoint *p, int n)
{
    XFillPolygon(dpy, back, gc, p, n, Convex, CoordModeOrigin);
}

/* Media symbols, drawn to the button's size */
static void icon(int b, int x, int y, int w, int h, unsigned long c)
{
    int s = (h < w ? h : w) * (b >= B_VDN ? 3 : 1) / (b >= B_VDN ? 4 : 2), cx = x + w / 2, cy = y + h / 2,
        lw = s / 8 > 1 ? s / 8 : 1;
    XPoint p[6];
    XSetForeground(dpy, gc, c);
    XSetLineAttributes(dpy, gc, (unsigned)lw, LineSolid, CapButt, JoinMiter);
    switch (b) {
    case B_PLAY:
        p[0].x = (short)(cx - s / 2); p[0].y = (short)(cy - s / 2);
        p[1].x = (short)(cx - s / 2); p[1].y = (short)(cy + s / 2);
        p[2].x = (short)(cx + s / 2); p[2].y = (short)cy;
        poly(p, 3);
        break;
    case B_PAUSE:
        XFillRectangle(dpy, back, gc, cx - s / 2, cy - s / 2, (unsigned)(s / 3), (unsigned)s);
        XFillRectangle(dpy, back, gc, cx + s / 2 - s / 3, cy - s / 2, (unsigned)(s / 3), (unsigned)s);
        break;
    case B_STOP:
        XFillRectangle(dpy, back, gc, cx - s * 2 / 5, cy - s * 2 / 5, (unsigned)(s * 4 / 5), (unsigned)(s * 4 / 5));
        break;
    case B_PREV: case B_NEXT: {
        int d = b == B_NEXT ? 1 : -1;
        XFillRectangle(dpy, back, gc, d > 0 ? cx + s / 2 - s / 6 : cx - s / 2, cy - s / 2, (unsigned)(s / 6 > 1 ? s / 6 : 2), (unsigned)s);
        p[0].x = (short)(cx - d * s / 2); p[0].y = (short)(cy - s / 2);
        p[1].x = (short)(cx - d * s / 2); p[1].y = (short)(cy + s / 2);
        p[2].x = (short)(cx + d * (s / 2 - s / 6)); p[2].y = (short)cy;
        poly(p, 3);
        break;
    }
    case B_VDN: case B_VUP: case B_MUTE: {
        int x0 = cx - s * 3 / 5;
        p[0].x = (short)x0;             p[0].y = (short)(cy - s / 5);
        p[1].x = (short)(x0 + s / 4);   p[1].y = (short)(cy - s / 5);
        p[2].x = (short)(x0 + s / 2);   p[2].y = (short)(cy - s / 2);
        p[3].x = (short)(x0 + s / 2);   p[3].y = (short)(cy + s / 2);
        p[4].x = (short)(x0 + s / 4);   p[4].y = (short)(cy + s / 5);
        p[5].x = (short)x0;             p[5].y = (short)(cy + s / 5);
        XFillPolygon(dpy, back, gc, p, 6, Nonconvex, CoordModeOrigin);
        x0 += s * 3 / 4;
        if (b == B_MUTE) {
            XDrawLine(dpy, back, gc, x0, cy - s / 4, x0 + s / 2, cy + s / 4);
            XDrawLine(dpy, back, gc, x0, cy + s / 4, x0 + s / 2, cy - s / 4);
        } else {
            XDrawLine(dpy, back, gc, x0, cy, x0 + s / 2, cy);
            if (b == B_VUP) XDrawLine(dpy, back, gc, x0 + s / 4, cy - s / 4, x0 + s / 4, cy + s / 4);
        }
        break;
    }
    }
    XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter);
}

static const char *const help_lines[] = {
    "Keys",
    "Enter, double-click   play the selected track",
    "Space                 pause / go on",
    "s                     stop",
    "n, Right / b, Left    next / back (start of track, or the one before)",
    "Shift+Right / Left    10 s on / back; or click or drag the time bar",
    "+  -  m               louder / softer / mute",
    "z  r                  shuffle on/off, repeat off/all/one",
    "Up Down PgUp PgDn     select; Home / End, j: the track playing",
    "Shift+Up, Shift+Down  move the selected track",
    "a  f  o               add files / a folder / a playlist",
    "w                     save the playlist",
    "Delete, Shift+Delete  remove the selected track / clear the playlist",
    "c                     compact window",
    "q                     quit (the playlist is kept)",
    "",
    "Drop files or folders here from a file manager. Mouse wheel over the",
    "controls: volume. Media keys work while the window has the focus.",
    "Settings: " XP_NAME " -d > ~/.config/tinyplayx/tinyplayxrc, then edit."
};

static void draw_list(void)
{
    int i, digits = 1, nw, tx0, y, sb = ntr > rows;
    char num[16];
    fill(C_BG, 0, list_y, win_w, list_h);
    if (show_help) {
        int n = (int)(sizeof help_lines / sizeof *help_lines);
        for (i = 0; i < n && (i + 1) * row_h <= list_h; i++)
            xbf_draw_fit(i ? tx : tb, back, PAD, list_y + i * row_h + A + 1, col[i ? C_FG : C_ACCENT],
                         help_lines[i], win_w - 2 * PAD, XBF_CUT_END);
        return;
    }
    if (!ntr) {
        const char *l1 = "Drop music files or folders here,", *l2 = "or press a (files), f (folder), o (playlist).";
        y = list_y + list_h / 2 - U / 2;
        xbf_draw_fit(tx, back, (win_w - xbf_fit_width(tx, l1, win_w - 2 * PAD)) / 2, y, col[C_DIM], l1, win_w - 2 * PAD, XBF_CUT_END);
        xbf_draw_fit(tx, back, (win_w - xbf_fit_width(tx, l2, win_w - 2 * PAD)) / 2, y + U + 2, col[C_DIM], l2, win_w - 2 * PAD, XBF_CUT_END);
        return;
    }
    for (i = ntr; i >= 10; i /= 10) digits++;
    nw = digits * xbf_char_width(tx);
    tx0 = PAD + nw + xbf_char_width(tx) * 2;
    for (i = 0; i < rows && top + i < ntr; i++) {
        int t = top + i, c = C_FG;
        y = list_y + i * row_h;
        if (t == sel) { fill(C_SEL_BG, 0, y, win_w - (sb ? sb_w : 0), row_h); c = C_SEL_FG; }
        if (t == cur) {
            int ix = PAD + nw - row_h + xbf_char_width(tx) / 2;
            icon(player ? (paused ? B_PAUSE : B_PLAY) : B_STOP, ix > 0 ? ix : 0, y, row_h, row_h, col[C_ACCENT]);
            if (t != sel) c = C_ACCENT;
        } else {
            snprintf(num, sizeof num, "%d", t + 1);
            xbf_draw(tx, back, PAD + nw - xbf_text_width(tx, num), y + A + 1, col[t == sel ? C_SEL_FG : C_DIM], num);
        }
        xbf_draw_fit_n(tx, back, tx0, y + A + 1, col[c], tr[t].path + tr[t].name_off, tr[t].name_len,
                       win_w - tx0 - PAD - (sb ? sb_w : 0), XBF_CUT_MIDDLE);
    }
    if (sb) {
        int th = list_h * rows / ntr, ty;
        if (th < U) th = U;
        ty = list_y + (list_h - th) * top / (ntr - rows);
        fill(C_PANEL_BG, win_w - sb_w, list_y, sb_w, list_h);
        fill(sb_drag ? C_ACCENT : C_BTN_HOVER, win_w - sb_w + 1, ty, sb_w - 2, th);
    }
    if (dnd.active && dnd.acceptable) {     /* where a drop goes */
        int r = drop_row(dnd.y) - top;
        if (r >= 0 && r <= rows) fill(C_ACCENT, 0, list_y + r * row_h - 1, win_w, 2);
    }
}

static void draw_status(void)
{
    char b[PATH_MAX + 64];
    const char *t = NULL;
    int c = C_STATUS_FG;
    fill(C_STATUS_BG, 0, status_y, win_w, status_h);
    fill(C_BORDER, 0, status_y, win_w, 1);
    if (mb_active) {
        int pw;
        t = "Save playlist as: ";
        pw = xbf_draw(tx, back, PAD, status_y + PAD / 2 + A, col[C_ACCENT], t);
        pw += xbf_draw_fit(tx, back, PAD + pw, status_y + PAD / 2 + A, col[C_SEL_FG], mb,
                           win_w - 3 * PAD - pw - xbf_char_width(tx), XBF_CUT_START);
        fill(C_SEL_FG, PAD + pw + 1, status_y + PAD / 2, xbf_char_width(tx), U);   /* cursor */
        return;
    }
    if (msg_until > now_ms()) { t = msg_text; c = msg_err ? C_ERROR : C_STATUS_FG; }
    else if (hover >= 0) t = tip[hover];
    else if (hover_bar && player)
        t = can_seek() ? "Click or drag to jump; Shift+Left / Shift+Right: 10 s back / on" :
            no_seek ? "This tinyplay cannot start partway into a file (no -s)" : "The length of this track is not known";
    else if (hover_row >= 0 && hover_row < ntr) t = tr[hover_row].path;
    else {
        snprintf(b, sizeof b, "%d track%s%s%s   \xC2\xB7   ? for keys", ntr, ntr == 1 ? "" : "s",
                 cfg.shuffle ? "   \xC2\xB7   shuffle" : "",
                 cfg.repeat == REP_ALL ? "   \xC2\xB7   repeat all" : cfg.repeat == REP_ONE ? "   \xC2\xB7   repeat one" : "");
        t = b;
        c = C_DIM;
    }
    xbf_draw_fit(tx, back, PAD, status_y + PAD / 2 + A, col[c], t, win_w - 2 * PAD,
                 hover_row >= 0 && t == tr[hover_row].path ? XBF_CUT_MIDDLE : XBF_CUT_END);
}

static void draw(void)
{
    char a[24], b[24], v[24];
    const char *title;
    int b0, y, vw, title_n;
    long el = seek_drag ? seek_preview : elapsed();

    if (back_w != win_w || back_h != win_h) {
        if (back) XFreePixmap(dpy, back);
        back = XCreatePixmap(dpy, win, (unsigned)win_w, (unsigned)win_h, (unsigned)DefaultDepth(dpy, scr));
        back_w = win_w;
        back_h = win_h;
    }
    layout();
    fill(C_PANEL_BG, 0, 0, win_w, panel_h);

    /* title and volume */
    y = PAD + A;
    if (muted) snprintf(v, sizeof v, "Muted");
    else snprintf(v, sizeof v, "Vol %d%%", steps_pct(vol_steps));
    vw = xbf_text_width(tx, v);
    xbf_draw(tx, back, win_w - PAD - vw, y, col[muted ? C_ERROR : C_DIM], v);
    if (cur >= 0 && (player || t_start)) {
        title = info.title[0] ? info.title : tr[cur].path + tr[cur].name_off;
        title_n = info.title[0] ? (int)strlen(title) : tr[cur].name_len;
    } else if (cur >= 0) {
        title = tr[cur].path + tr[cur].name_off;
        title_n = tr[cur].name_len;
    } else {
        title = ntr ? "Stopped" : XP_NAME;
        title_n = (int)strlen(title);
    }
    xbf_draw_fit_n(tb, back, PAD, y, col[C_PANEL_FG], title, title_n, win_w - 3 * PAD - vw, XBF_CUT_END);

    /* state and format */
    y += U;
    if (player) {
        snprintf(a, sizeof a, "%s", paused ? "Paused" : looping ? "Looping" : "Playing");
        b0 = xbf_draw(tx, back, PAD, y, col[paused ? C_ERROR : C_ACCENT], a);
        if (info.info[0])
            xbf_draw_fit(tx, back, PAD + b0, y, col[C_DIM], " \xC2\xB7 ", win_w, XBF_CUT_END),
            xbf_draw_fit(tx, back, PAD + b0 + xbf_text_width(tx, " \xC2\xB7 "), y, col[C_DIM], info.info,
                         win_w - 2 * PAD - b0 - xbf_text_width(tx, " \xC2\xB7 "), XBF_CUT_END);
    } else if (cur >= 0) {
        xbf_draw(tx, back, PAD, y, col[C_DIM], "Stopped");
    }

    /* progress */
    fmt_time(a, sizeof a, el);
    if (player && info.dur > 0) fmt_time(b, sizeof b, info.dur); else copy(b, sizeof b, "--:--");
    xbf_draw(tx, back, prog_x - PAD - xbf_text_width(tx, a), prog_y + prog_h / 2 + A / 2, col[seek_drag ? C_ACCENT : C_FG], a);
    xbf_draw(tx, back, prog_x + prog_w + PAD, prog_y + prog_h / 2 + A / 2, col[C_DIM], b);
    fill(C_BTN_BG, prog_x, prog_y, prog_w, prog_h);
    if (player && info.dur > 0)
        fill(C_ACCENT, prog_x, prog_y, (int)((long long)prog_w * (el < info.dur ? el : info.dur) / info.dur), prog_h);
    frame(seek_drag || (hover_bar && can_seek()) ? C_ACCENT : C_BORDER, prog_x, prog_y, prog_w, prog_h);

    /* buttons */
    for (b0 = 0; b0 < NB; b0++) {
        int on = (b0 == B_SHUF && cfg.shuffle) || (b0 == B_REP && cfg.repeat) || (b0 == B_MUTE && muted) ||
                 (b0 == B_PAUSE && paused) || (b0 == B_MINI && compact);
        fill(on ? C_BTN_ON : b0 == hover ? C_BTN_HOVER : C_BTN_BG, bt[b0].x, bt[b0].y, bt[b0].w, bt[b0].h);
        frame(C_BORDER, bt[b0].x, bt[b0].y, bt[b0].w, bt[b0].h);
        if (btn_text(b0))
            xbf_draw(tx, back, bt[b0].x + PAD, bt[b0].y + (bt[b0].h - U) / 2 + A, col[C_BTN_FG], btn_text(b0));
        else
            icon(b0, bt[b0].x, bt[b0].y, bt[b0].w, bt[b0].h, col[C_BTN_FG]);
    }
    fill(C_BORDER, 0, panel_h, win_w, 1);
    draw_list();
    draw_status();
    XCopyArea(dpy, back, win, gc, 0, 0, (unsigned)win_w, (unsigned)win_h, 0, 0);
    XFlush(dpy);
    need_draw = 0;
}

/* A long scan (a big folder dropped) shows how far it has come, every
   quarter second; X events wait until it is done. */

static void scan_progress(void)
{
    static unsigned count;
    long long t;
    if (!win || ++count & 255) return;      /* the clock every 256 entries */
    t = now_ms();
    if (!scan_next) { scan_next = t + 250; return; }
    if (t < scan_next) return;
    scan_next = t + 250;
    msg(0, "Adding\xE2\x80\xA6 %d tracks", ntr);
    draw();
}

static int list_row(int y)          /* playlist index under y, or -1 */
{
    int r;
    if (y < list_y || y >= list_y + rows * row_h) return -1;
    r = top + (y - list_y) / row_h;
    return r < ntr ? r : -1;
}

static int drop_row(int y)          /* insert position for a drop at y */
{
    int r;
    if (y < list_y) return ntr;
    r = top + (y - list_y + row_h / 2) / row_h;
    return r > ntr ? ntr : r;
}

static int button_at(int x, int y)
{
    int b;
    for (b = 0; b < NB; b++)
        if (x >= bt[b].x && x < bt[b].x + bt[b].w && y >= bt[b].y && y < bt[b].y + bt[b].h) return b;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Input                                                                     */
/* ------------------------------------------------------------------------- */

static void set_compact(int on)
{
    if (on == compact) return;
    compact = on;
    layout();
    if (compact) { full_h = win_h; XResizeWindow(dpy, win, (unsigned)win_w, (unsigned)(panel_h + 1 + status_h)); }
    else XResizeWindow(dpy, win, (unsigned)win_w, (unsigned)(full_h > panel_h + 4 * U ? full_h : panel_h + 12 * U));
    need_draw = 1;
}

static void start_save(void)
{
    const char *h = getenv("HOME");
    snprintf(mb, sizeof mb, "%s/playlist.m3u", last_dir[0] ? last_dir : h ? h : ".");
    mb_active = 1;
    need_draw = 1;
}

static void quit(void);

static void button(int b)
{
    switch (b) {
    case B_PREV: prev(); break;
    case B_PLAY:
        if (player && paused && (sel == cur || !ntr)) pause_toggle();
        else if (ntr) play(clampi(sel, 0, ntr - 1), 1);
        break;
    case B_PAUSE:
        if (player) pause_toggle();
        else if (ntr) play(cur >= 0 ? cur : clampi(sel, 0, ntr - 1), 1);
        break;
    case B_STOP: stop_player(); set_window_title(); break;
    case B_NEXT: next(1); break;
    case B_VDN: volume(-1); break;
    case B_VUP: volume(1); break;
    case B_MUTE: mute_toggle(); break;
    case B_SHUF: {
        int i;
        cfg.shuffle = !cfg.shuffle;
        for (i = 0; i < ntr; i++) tr[i].played = i == cur;
        msg(0, "Shuffle %s", cfg.shuffle ? "on" : "off");
        break;
    }
    case B_REP:
        cfg.repeat = (cfg.repeat + 1) % 3;
        if (cfg.repeat == REP_ONE && player) msg(0, "Repeat one: this track plays again at its end, then loops without gaps");
        else if (looping) msg(0, "%s: this track keeps looping until Next or Stop", rep_label[cfg.repeat]);
        else msg(0, "%s", rep_label[cfg.repeat]);
        break;
    case B_ADD: open_dialog(DLG_FILE); break;
    case B_DIR: open_dialog(DLG_DIR); break;
    case B_LOAD: open_dialog(DLG_LOAD); break;
    case B_SAVE: if (ntr) start_save(); else msg(1, "The playlist is empty"); break;
    case B_DEL: remove_track(sel); break;
    case B_CLR: clear_tracks(); msg(0, "Playlist cleared"); break;
    case B_MINI: set_compact(!compact); break;
    }
    need_draw = 1;
}

static void key_minibuffer(KeySym ks, const char *buf, int n)
{
    if (ks == XK_Escape) { mb_active = 0; msg(0, "Not saved"); return; }
    if (ks == XK_Return || ks == XK_KP_Enter) {
        char p[PATH_MAX], *s;
        mb_active = 0;
        copy(p, sizeof p, trim(mb));
        expand_home(p, sizeof p);
        if (!*p) return;
        if (!strchr(base_name(p), '.')) strncat(p, ".m3u", sizeof p - strlen(p) - 1);
        if (save_m3u(p, 0)) {
            msg(0, "Saved %d track%s to %s", ntr, ntr == 1 ? "" : "s", p);
            copy(last_dir, sizeof last_dir, p);
            if ((s = strrchr(last_dir, '/'))) *s = '\0';
        }
        return;
    }
    if (ks == XK_BackSpace) {
        size_t l = strlen(mb);
        while (l && (mb[l - 1] & 0xC0) == 0x80) l--;    /* whole UTF-8 character */
        if (l) l--;
        mb[l] = '\0';
        return;
    }
    if (n == 1 && buf[0] == 21) { mb[0] = '\0'; return; }       /* Ctrl+U */
    if (n == 1 && (unsigned char)buf[0] >= 32 && buf[0] != 127) {
        size_t l = strlen(mb);
        l += (size_t)put_utf8(mb + l, (int)(sizeof mb - l), (unsigned char)buf[0]);  /* Latin-1 */
        mb[l] = '\0';
    }
}

static void key(XKeyEvent *k)
{
    char buf[8];
    KeySym ks;
    int n = XLookupString(k, buf, sizeof buf, &ks, NULL), shift = k->state & ShiftMask;
    need_draw = 1;
    if (mb_active) { key_minibuffer(ks, buf, n); return; }
    if (show_help) { show_help = 0; if (ks == XK_Escape || ks == XK_question || ks == XK_F1) return; }
    switch (ks) {
    case XK_Return: case XK_KP_Enter: if (ntr) play(clampi(sel, 0, ntr - 1), 1); return;
    case XK_space: button(B_PAUSE); return;
    case XK_Right: if (shift) seek_to(elapsed() + 10000); else button(B_NEXT); return;
    case XK_Left: if (shift) seek_to(elapsed() - 10000); else button(B_PREV); return;
    case XK_Up: case XK_KP_Up:
        if (shift) move_track(sel, -1); else if (sel > 0) sel--;
        ensure_visible(sel);
        return;
    case XK_Down: case XK_KP_Down:
        if (shift) move_track(sel, 1); else if (sel < ntr - 1) sel++;
        ensure_visible(sel);
        return;
    case XK_Page_Up: sel = clampi(sel - (rows > 1 ? rows - 1 : 1), 0, ntr - 1); ensure_visible(sel); return;
    case XK_Page_Down: sel = clampi(sel + (rows > 1 ? rows - 1 : 1), 0, ntr - 1); ensure_visible(sel); return;
    case XK_Home: sel = 0; ensure_visible(sel); return;
    case XK_End: sel = ntr ? ntr - 1 : 0; ensure_visible(sel); return;
    case XK_Delete: case XK_KP_Delete: button(shift ? B_CLR : B_DEL); return;
    case XK_KP_Add: button(B_VUP); return;
    case XK_KP_Subtract: button(B_VDN); return;
    case XK_F1: show_help = 1; return;
    case 0x1008FF14: button(B_PAUSE); return;     /* XF86AudioPlay */
    case 0x1008FF31: if (player && !paused) pause_toggle(); return;             /* XF86AudioPause */
    case 0x1008FF15: button(B_STOP); return;
    case 0x1008FF16: button(B_PREV); return;
    case 0x1008FF17: button(B_NEXT); return;
    case 0x1008FF11: button(B_VDN); return;
    case 0x1008FF13: button(B_VUP); return;
    case 0x1008FF12: button(B_MUTE); return;
    }
    if (n != 1) return;
    switch (buf[0]) {
    case 'n': button(B_NEXT); break;
    case 'b': button(B_PREV); break;
    case 's': button(B_STOP); break;
    case 'p': button(B_PAUSE); break;
    case '+': case '=': button(B_VUP); break;
    case '-': button(B_VDN); break;
    case 'm': button(B_MUTE); break;
    case 'z': button(B_SHUF); break;
    case 'r': button(B_REP); break;
    case 'a': button(B_ADD); break;
    case 'f': button(B_DIR); break;
    case 'o': button(B_LOAD); break;
    case 'w': button(B_SAVE); break;
    case 'c': button(B_MINI); break;
    case 'j': if (cur >= 0) { sel = cur; ensure_visible(sel); } break;
    case '?': case 'h': show_help = 1; break;
    case 'q': quit(); break;
    }
}

static void scroll_to(int y)        /* scrollbar drag */
{
    if (ntr <= rows) return;
    top = clampi((y - list_y) * ntr / (list_h > 0 ? list_h : 1) - rows / 2, 0, ntr - rows);
    need_draw = 1;
}

static int on_bar(int x, int y)     /* the progress bar, with some room around it */
{
    int slack = (U - prog_h) / 2 + 2;
    return x >= prog_x - 2 && x <= prog_x + prog_w + 2 && y >= prog_y - slack && y < prog_y + prog_h + slack;
}

static long bar_ms(int x)
{
    return (long)((long long)clampi(x - prog_x, 0, prog_w) * info.dur / (prog_w > 0 ? prog_w : 1));
}

static void press(XButtonEvent *e)
{
    int b, r;
    if (mb_active) return;
    if (show_help) { show_help = 0; need_draw = 1; return; }
    if (e->button == Button4 || e->button == Button5) {
        int up = e->button == Button4;
        if (e->y < panel_h) volume(up ? 1 : -1);
        else { top = clampi(top + (up ? -3 : 3), 0, ntr > rows ? ntr - rows : 0); need_draw = 1; }
        return;
    }
    if (e->button != Button1) return;
    if ((b = button_at(e->x, e->y)) >= 0) { button(b); return; }
    if (on_bar(e->x, e->y)) {
        if (can_seek()) {
            seek_drag = 1;
            seek_track = cur;
            seek_preview = bar_ms(e->x);
        } else if (player) {
            msg(0, "%s", no_seek ? "This tinyplay cannot start partway into a file (no -s)" : "The length of this track is not known");
        }
        need_draw = 1;
        return;
    }
    if (ntr > rows && e->x >= win_w - sb_w && e->y >= list_y && e->y < status_y) {
        sb_drag = 1;
        scroll_to(e->y);
        return;
    }
    if ((r = list_row(e->y)) >= 0) {
        long long t = now_ms();
        sel = r;
        if (r == last_click_row && t - last_click < 400) { play(r, 1); last_click_row = -1; }
        else { last_click = t; last_click_row = r; }
        need_draw = 1;
    }
}

static void motion(int x, int y)
{
    int h = button_at(x, y), r = h < 0 ? list_row(y) : -1, hb = on_bar(x, y);
    if (sb_drag) { scroll_to(y); return; }
    if (seek_drag) { seek_preview = bar_ms(x); need_draw = 1; return; }
    if (h != hover || r != hover_row || hb != hover_bar) { hover = h; hover_row = r; hover_bar = hb; need_draw = 1; }
}

/* ------------------------------------------------------------------------- */
/* Start, loop, end                                                          */
/* ------------------------------------------------------------------------- */

static void on_signal(int s)
{
    int e = errno;
    if (s != SIGCHLD) got_quit = 1;
    if (write(sig_pipe[1], "x", 1) < 0) { /* nothing to do */ }
    errno = e;
}

static void quit(void)
{
    stop_player();
    if (dlg_pid) kill(dlg_pid, SIGTERM);
    if (cfg.remember) save_m3u(state_path, 1);
    quit_now = 1;
}

static unsigned long alloc_col(const char *s, const char *fallback)
{
    XColor c;
    Colormap cm = DefaultColormap(dpy, scr);
    if (XParseColor(dpy, cm, s, &c) && XAllocColor(dpy, cm, &c)) return c.pixel;
    msg(1, "Colour \"%s\" not understood", s);
    if (XParseColor(dpy, cm, fallback, &c) && XAllocColor(dpy, cm, &c)) return c.pixel;
    return WhitePixel(dpy, scr);
}

/* Window icon: the shapes of desktop/tinyplayx.svg (a 256-unit square),
   drawn at 16, 32 and 48 pixels with 4x4 samples a pixel, in the rc
   colours (panel_bg, border, accent). Keep the two in step. */
static int in_rrect(double x, double y, double lo, double hi, double r)
{
    double cx = x < lo + r ? lo + r : x > hi - r ? hi - r : x;
    double cy = y < lo + r ? lo + r : y > hi - r ? hi - r : y;
    if (x < lo || x > hi || y < lo || y > hi) return 0;
    return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
}

static int in_head(double x, double y, double cx, double cy)
{
    /* ellipse rx 34, ry 24, turned -25 degrees */
    double dx = x - cx, dy = y - cy;
    double u = 0.906308 * dx - 0.422618 * dy, v = 0.422618 * dx + 0.906308 * dy;
    return u * u / (34.0 * 34.0) + v * v / (24.0 * 24.0) <= 1.0;
}

static int icon_layer(double x, double y)   /* 0 none, 1 background, 2 rim, 3 note */
{
    double t;
    if (in_head(x, y, 86, 182) || in_head(x, y, 178, 160)) return 3;
    if ((x >= 106 && x <= 120 && y >= 70 && y <= 180) || (x >= 198 && x <= 212 && y >= 48 && y <= 158)) return 3;
    t = (x - 106) * 22.0 / 106.0;               /* the beam */
    if (x >= 106 && x <= 212 && y >= 70 - t && y <= 98 - t) return 3;
    if (in_rrect(x, y, 14, 242, 46)) return 1;
    if (in_rrect(x, y, 10, 246, 50)) return 2;
    return 0;
}

static void set_icon(void)
{
    static const int sizes[3] = { 16, 32, 48 };
    unsigned long rgb[4] = { 0, 0x262626, 0x444444, 0x5a9ae0 }, *data, *p;
    int layer_col[4] = { -1, C_PANEL_BG, C_BORDER, C_ACCENT }, k, n = 0, x, y, sx, sy;
    XColor xc;
    for (k = 1; k < 4; k++)
        if (XParseColor(dpy, DefaultColormap(dpy, scr), col_str[layer_col[k]], &xc))
            rgb[k] = (unsigned long)(xc.red >> 8) << 16 | (unsigned long)(xc.green >> 8) << 8 | (xc.blue >> 8);
    for (k = 0; k < 3; k++) n += 2 + sizes[k] * sizes[k];
    if (!(p = data = malloc((size_t)n * sizeof *data))) return;
    for (k = 0; k < 3; k++) {
        int sz = sizes[k];
        *p++ = (unsigned long)sz;
        *p++ = (unsigned long)sz;
        for (y = 0; y < sz; y++)
            for (x = 0; x < sz; x++, p++) {
                unsigned long r = 0, g = 0, b = 0, a = 0;
                for (sy = 0; sy < 4; sy++)
                    for (sx = 0; sx < 4; sx++) {
                        int l = icon_layer((x + (sx + 0.5) / 4) * 256.0 / sz, (y + (sy + 0.5) / 4) * 256.0 / sz);
                        if (!l) continue;
                        r += rgb[l] >> 16; g += rgb[l] >> 8 & 255; b += rgb[l] & 255; a++;
                    }
                *p = a ? (a * 255 / 16) << 24 | (r / a) << 16 | (g / a) << 8 | (b / a) : 0;
            }
    }
    XChangeProperty(dpy, win, XInternAtom(dpy, "_NET_WM_ICON", False), XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)data, n);
    free(data);
}

/* ------------------------------------------------------------------------- */
/* One tinyplayx per display: files opened later are handed to it           */
/* ------------------------------------------------------------------------- */
/* The tinyplayx running owns the selection TINYPLAYX_INSTANCE. A second one
 * started with files appends a block to the TINYPLAYX_COMMAND property of
 * the owner's window and exits: a mode letter (P play, E add, R raise),
 * then each path after a newline, then a 0 byte. Appending is atomic, so
 * several started at once (a file manager opening files one by one) do not
 * mix; the owner reads and deletes the property in one request. */
static int handover_failed;

static int handover_error(Display *d, XErrorEvent *e)
{
    (void)d; (void)e;
    handover_failed = 1;            /* e.g. the owner went away meanwhile */
    return 0;
}

static int hand_over(char **paths, int n, char mode)
{
    Window owner = XGetSelectionOwner(dpy, a_instance);
    char *buf, abs[PATH_MAX];
    size_t len = 1, cap = 1, l;
    int i;
    XErrorHandler old;
    if (owner == None) return 0;
    for (i = 0; i < n; i++) cap += strlen(paths[i]) + PATH_MAX + 2;
    if (!(buf = malloc(cap + 1))) return 0;
    buf[0] = mode;
    for (i = 0; i < n; i++) {
        absolute(abs, sizeof abs, NULL, paths[i]);
        l = strlen(abs);
        buf[len++] = '\n';
        memcpy(buf + len, abs, l);
        len += l;
    }
    buf[len++] = '\0';
    handover_failed = 0;
    old = XSetErrorHandler(handover_error);
    XChangeProperty(dpy, owner, a_command, XA_STRING, 8, PropModeAppend, (unsigned char *)buf, (int)len);
    XSync(dpy, False);
    XSetErrorHandler(old);
    free(buf);
    return !handover_failed;
}

static void raise_window(void)
{
    XEvent e;
    XMapRaised(dpy, win);
    memset(&e, 0, sizeof e);            /* and ask the window manager for the focus */
    e.xclient.type = ClientMessage;
    e.xclient.window = win;
    e.xclient.message_type = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    e.xclient.format = 32;
    e.xclient.data.l[0] = 1;            /* from an application */
    XSendEvent(dpy, RootWindow(dpy, scr), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
}

static void take_commands(void)
{
    Atom type;
    int fmt;
    unsigned long n = 0, after;
    unsigned char *data = NULL;
    char *p, *end;
    if (XGetWindowProperty(dpy, win, a_command, 0, 1L << 24, True, AnyPropertyType,
                           &type, &fmt, &n, &after, &data) != Success || !data) return;
    for (p = (char *)data, end = p + n; p < end; p += strlen(p) + 1) {
        char mode = *p, *line, *save = NULL;
        int before = ntr, added = 0;
        if (!mode) continue;
        for (line = strtok_r(p + 1, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
            added += add_path(line, 1, 0);
        if (mode == 'P' && added) play(before, 1);
        if (mode != 'R' && added) msg(0, "Added %d track%s", added, added == 1 ? "" : "s");
        if (mode != 'E') raise_window();
        need_draw = 1;
    }
    XFree(data);
}

static void setup_x(void)
{
    const xbf_font *f = NULL;
    int i, w, h;
    XSizeHints *hints;
    static const char cls[] = XP_NAME "\0TinyPlayX";

    for (i = 0; i < NFONTS; i++) if (!strcmp(fonts[i].name, cfg.font)) f = fonts[i].font;
    if (!f) { msg(1, "Font %s is not built in; using 6x13", cfg.font); f = &xbf_fixed_6x13; }
    ui_scale = cfg.scale ? cfg.scale : DisplayHeight(dpy, scr) >= 2000 ? DisplayHeight(dpy, scr) / 1000 : 1;
    ui_font = f;
    for (i = 0; i < NCOL; i++) col[i] = alloc_col(col_str[i], "#808080");

    U = f->height * ui_scale;
    w = cfg.width * U / 13;
    h = cfg.height * U / 13;
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0, (unsigned)w, (unsigned)h, 0, col[C_FG], col[C_BG]);
    win_w = w;
    win_h = h;
    XStoreName(dpy, win, XP_NAME);
    XChangeProperty(dpy, win, XA_WM_CLASS, XA_STRING, 8, PropModeReplace, (const unsigned char *)cls, sizeof cls);
    a_wm_protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
    a_wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    a_net_wm_name = XInternAtom(dpy, "_NET_WM_NAME", False);
    a_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    XSetWMProtocols(dpy, win, &a_wm_delete, 1);
    if ((hints = XAllocSizeHints())) {
        hints->flags = PMinSize;
        hints->min_width = 160 * U / 13;
        hints->min_height = 90 * U / 13;
        XSetWMNormalHints(dpy, win, hints);
        XFree(hints);
    }
    set_icon();
    XSelectInput(dpy, win, ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask |
                 PointerMotionMask | LeaveWindowMask | StructureNotifyMask | PropertyChangeMask);
    gc = XCreateGC(dpy, win, 0, NULL);
    tx = xbf_create(dpy, win, f, ui_scale);
    tb = cfg.bold_title && f == &xbf_fixed_6x13 ? xbf_create(dpy, win, &xbf_fixed_6x13b, ui_scale) : tx;
    if (!tx || !tb) { fprintf(stderr, XP_NAME ": cannot upload the font\n"); exit(1); }
    U = xbf_line_height(tx);
    A = xbf_ascent(tx);
    PAD = U / 2 > 3 ? U / 2 : 3;
    dnd_init();
    XSetErrorHandler(x_error);
    set_window_title();
    if (cfg.single_instance && XGetSelectionOwner(dpy, a_instance) == None)
        XSetSelectionOwner(dpy, a_instance, win, CurrentTime);
    XMapWindow(dpy, win);
}

static void event(XEvent *e)
{
    switch (e->type) {
    case Expose: if (!e->xexpose.count) need_draw = 1; break;
    case ConfigureNotify:
        if (e->xconfigure.width != win_w || e->xconfigure.height != win_h) {
            win_w = e->xconfigure.width;
            win_h = e->xconfigure.height;
            need_draw = 1;
        }
        break;
    case KeyPress: key(&e->xkey); break;
    case ButtonPress: press(&e->xbutton); break;
    case ButtonRelease:
        if (sb_drag) { sb_drag = 0; need_draw = 1; }
        if (seek_drag) {
            seek_drag = 0;
            need_draw = 1;
            if (cur == seek_track) seek_to(bar_ms(e->xbutton.x));  /* not if the track changed meanwhile */
        }
        break;
    case MotionNotify: motion(e->xmotion.x, e->xmotion.y); break;
    case LeaveNotify: if (hover >= 0 || hover_row >= 0 || hover_bar) { hover = hover_row = -1; hover_bar = 0; need_draw = 1; } break;
    case ClientMessage: {
        XClientMessageEvent *m = &e->xclient;
        if (m->message_type == a_wm_protocols && (Atom)m->data.l[0] == a_wm_delete) quit();
        else if (m->message_type == dnd.XdndEnter)    dnd_enter(m);
        else if (m->message_type == dnd.XdndPosition) dnd_position(m);
        else if (m->message_type == dnd.XdndLeave)    { dnd.active = 0; dnd.source = None; need_draw = 1; }
        else if (m->message_type == dnd.XdndDrop)     dnd_drop(m);
        break;
    }
    case PropertyNotify:
        if (e->xproperty.atom == a_command && e->xproperty.state == PropertyNewValue) take_commands();
        break;
    case SelectionRequest: {            /* TINYPLAYX_INSTANCE holds no data: refuse */
        XEvent r;
        memset(&r, 0, sizeof r);
        r.xselection.type = SelectionNotify;
        r.xselection.requestor = e->xselectionrequest.requestor;
        r.xselection.selection = e->xselectionrequest.selection;
        r.xselection.target = e->xselectionrequest.target;
        r.xselection.property = None;
        r.xselection.time = e->xselectionrequest.time;
        XSendEvent(dpy, r.xselection.requestor, False, NoEventMask, &r);
        break;
    }
    case SelectionNotify:
        if (e->xselection.selection == dnd.XdndSelection) dnd_selection(&e->xselection);
        break;
    }
}

static void usage(void)
{
    printf("usage: " XP_NAME " [-c rcfile] [-d] [-e] [-n] [file | folder | playlist.m3u ...]\n"
           "       " XP_NAME " -i file...\n"
           "  -c FILE  read this rc file\n"
           "  -d       print the settings in effect as an rc file, and exit\n"
           "  -e       add the files to the playlist without playing them\n"
           "  -n       a new tinyplayx, even if one is running\n"
           "  -V       print the version (also --version)\n"
           "  -i       print the title, format and duration tinyplayx reads from files\n"
           "Files named here are added and the first one plays; with none, the last\n"
           "session's playlist comes back. If tinyplayx is running already, the files\n"
           "go to it (or it comes to the front). Press ? in the window for the keys.\n");
}

int main(int argc, char **argv)
{
    int i, files = 0, dump = 0, restored = 0, rc_given = 0, enqueue = 0, new_one = 0;
    char **fargs = calloc((size_t)argc + 1, sizeof *fargs);
    struct sigaction sa;

    if (!fargs) return 1;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) { copy(rc_path, sizeof rc_path, argv[++i]); rc_given = 1; }
        else if (!strcmp(argv[i], "-d")) dump = 1;
        else if (!strcmp(argv[i], "-i") && i + 1 < argc) {      /* what probe() reads */
            char d[24];
            set_defaults();
            for (i++; i < argc; i++) {
                probe(argv[i], &info);
                if (info.dur) fmt_time(d, sizeof d, info.dur); else copy(d, sizeof d, "?");
                printf("%s\n  title: %s\n  format: %s\n  duration: %s (%ld ms)\n", argv[i],
                       info.title[0] ? info.title : "-", info.info[0] ? info.info : "-", d, info.dur);
            }
            return 0;
        }
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(); return 0; }
        else if (!strcmp(argv[i], "-V") || !strcmp(argv[i], "--version")) { puts(XP_NAME " " XP_VERSION); return 0; }
        else if (!strcmp(argv[i], "-e")) enqueue = 1;
        else if (!strcmp(argv[i], "-n")) new_one = 1;
        else if (!strcmp(argv[i], "--")) { while (++i < argc) fargs[files++] = argv[i]; }
        else if (argv[i][0] == '-' && argv[i][1]) { usage(); return 2; }
        else fargs[files++] = argv[i];
    }
    set_defaults();
    config_paths();
    read_rc(rc_path, rc_given || getenv("TINYPLAYXRC") != NULL);
    if (dump) { dump_rc(stdout); return 0; }
    vol_steps = pct_steps(cfg.volume);
    srand((unsigned)time(NULL) ^ (unsigned)getpid());

    if (pipe(sig_pipe)) return 1;
    fcntl(sig_pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(sig_pipe[1], F_SETFL, O_NONBLOCK);
    fcntl(sig_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(sig_pipe[1], F_SETFD, FD_CLOEXEC);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (!(dpy = XOpenDisplay(NULL))) { fprintf(stderr, XP_NAME ": cannot open display\n"); return 1; }
    scr = DefaultScreen(dpy);
    a_instance = XInternAtom(dpy, "TINYPLAYX_INSTANCE", False);
    a_command = XInternAtom(dpy, "TINYPLAYX_COMMAND", False);
    if (cfg.single_instance && !new_one && hand_over(fargs, files, !files ? 'R' : enqueue ? 'E' : 'P'))
        return 0;                       /* the tinyplayx running has them */
    if (!cfg.start_dir[0]) { const char *h = getenv("HOME"); copy(cfg.start_dir, sizeof cfg.start_dir, h ? h : "/"); }
    copy(last_dir, sizeof last_dir, cfg.start_dir);

    /* Files named: they are the playlist, and the first plays. With -e they
       are added to the last session's playlist instead, and nothing plays. */
    if ((!files || enqueue) && cfg.remember) {
        restored = load_m3u(state_path, 1);
        if (cur >= ntr) cur = -1;
        sel = clampi(sel, 0, ntr ? ntr - 1 : 0);
    }
    for (i = 0; i < files; i++) add_user_path(fargs[i]);
    free(fargs);
    setup_x();
    if (files && !enqueue && ntr) play(0, 1);
    else if (restored) msg(0, "%d track%s from last time   \xC2\xB7   Enter plays", restored, restored == 1 ? "" : "s");

    while (!quit_now) {
        fd_set rd;
        struct timeval tv, *tvp = NULL;
        int xfd = ConnectionNumber(dpy), maxfd = xfd, st;
        long long now;
        pid_t p;

        while (!quit_now && XPending(dpy)) {
            XEvent e;
            XNextEvent(dpy, &e);
            event(&e);
        }
        if (quit_now) break;
        if (got_quit) { quit(); break; }
        while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
            if (p == player) player_ended(st);
            else if (p == dlg_pid) dlg_pid = 0;
        }
        flush_sigq();
        sync_paused();
        now = now_ms();
        if (msg_until && now >= msg_until) { msg_until = 0; need_draw = 1; }
        if (player && !paused && t_start) {
            static long shown = -1;
            if (elapsed() / 1000 != shown) { shown = elapsed() / 1000; need_draw = 1; }
        }
        if (need_draw) draw();

        FD_ZERO(&rd);
        FD_SET(xfd, &rd);
        FD_SET(sig_pipe[0], &rd);
        if (sig_pipe[0] > maxfd) maxfd = sig_pipe[0];
        if (player_fd >= 0) { FD_SET(player_fd, &rd); if (player_fd > maxfd) maxfd = player_fd; }
        if (dlg_fd >= 0) { FD_SET(dlg_fd, &rd); if (dlg_fd > maxfd) maxfd = dlg_fd; }
        if (sigq_n && player && !paused) { tv.tv_sec = 0; tv.tv_usec = 30000; tvp = &tv; }
        else if (player) { tv.tv_sec = 0; tv.tv_usec = 250000; tvp = &tv; }
        else if (msg_until) {
            long long l = msg_until - now;
            if (l < 0) l = 0;
            tv.tv_sec = (long)(l / 1000);
            tv.tv_usec = (long)(l % 1000) * 1000;
            tvp = &tv;
        }
        XFlush(dpy);
        if (select(maxfd + 1, &rd, NULL, NULL, tvp) < 0) continue;
        if (FD_ISSET(sig_pipe[0], &rd)) { char b[64]; while (read(sig_pipe[0], b, sizeof b) > 0) ; }
        if (player_fd >= 0 && FD_ISSET(player_fd, &rd)) read_player(0);
        if (dlg_fd >= 0 && FD_ISSET(dlg_fd, &rd)) read_dialog();
    }
    XCloseDisplay(dpy);
    return 0;
}

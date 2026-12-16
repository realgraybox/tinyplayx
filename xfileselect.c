/*
 * Copyright (C) 2026 M. Glargaard, aka graybox
 *
 * This software is provided "as-is", without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would
 *    be appreciated but is not required.
 *
 * 2. Altered source versions must be plainly marked as such, and must not
 *    be misrepresented as being the original software.
 *
 * 3. This notice may not be removed or altered from any source distribution.
 */
// xfileselect.c

// 64-bit file sizes and inode numbers in 32-bit builds too, where the C
// library supports it. Only takes effect if no system header came before
// (a program that includes this file should define it itself, first).
// Folders are read without the C library anyway: see "Reading folders".
#if !defined(_FILE_OFFSET_BITS) && !defined(_FEATURES_H)
#define _FILE_OFFSET_BITS 64
#endif

#include "xfileselect.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/time.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

// Text is drawn with xbmfont (embedded bitmap fonts, xbmfont/), so it looks
// the same on every X server and file names can be UTF-8. This file provides
// the xbmfont implementation unless FC_NO_XBMFONT_IMPLEMENTATION is defined
// (for a program that compiles it elsewhere).
#if !defined(FC_NO_XBMFONT_IMPLEMENTATION) && !defined(XBMFONT_IMPLEMENTATION)
#define XBMFONT_IMPLEMENTATION
#endif
#include "xbmfont.h"

static char *fc_strdup(const char *s)  {
    size_t n = strlen(s) + 1;
    char *d = malloc(n);

    if (d)
        memcpy(d, s, n);

    return d;
}

// ----------------------------
// Visual / behavior configuration
// Override these in your main program before including this file.
// ----------------------------

#ifndef FC_DEFAULT_WIDTH
#define FC_DEFAULT_WIDTH        500
#endif

#ifndef FC_DEFAULT_HEIGHT
#define FC_DEFAULT_HEIGHT       300
#endif

// Font and scale: any xbmfont font, e.g. #define FC_FONT xbf_fixed_10x20
// after including "fonts/xbf_fixed_10x20.h"; FC_FONT_SCALE 2 doubles it.
#ifndef FC_FONT
#include "fonts/xbf_fixed_6x13.h"
#define FC_FONT                 xbf_fixed_6x13
#endif
#ifndef FC_FONT_SCALE
#define FC_FONT_SCALE           1
#endif

// Font for the next dialog (x11_filechooser_font); NULL = FC_FONT
static const xbf_font *fc_font = NULL;
static int fc_font_scale = FC_FONT_SCALE;

// Sizes below (FC_DEFAULT_WIDTH, paddings, text positions ...) are for a
// 13 px font such as 6x13; they grow in step with a bigger font.
#define FCU(fc, x) (((x) * (fc)->unit + 6) / 13)

// Colors (as hex strings for parsing)
#ifndef FC_HEADER_BG_COLOR
#define FC_HEADER_BG_COLOR      "#222222"
#endif

#ifndef FC_HEADER_FG_COLOR
#define FC_HEADER_FG_COLOR      "#ffffff"
#endif

#ifndef FC_LIST_BG_COLOR
#define FC_LIST_BG_COLOR        "#222222"
#endif

#ifndef FC_LIST_FG_COLOR
#define FC_LIST_FG_COLOR        "#666666"
#endif

#ifndef FC_LIST_SEL_BG_COLOR
#define FC_LIST_SEL_BG_COLOR    "#666666"
#endif

#ifndef FC_LIST_SEL_FG_COLOR
#define FC_LIST_SEL_FG_COLOR    "#ffffff"
#endif

#ifndef FC_STATUS_BG_COLOR
#define FC_STATUS_BG_COLOR      "#222222"
#endif

#ifndef FC_STATUS_FG_COLOR
#define FC_STATUS_FG_COLOR      "#ffffff"
#endif

#ifndef FC_SEPARATOR_COLOR
#define FC_SEPARATOR_COLOR      "#666666"
#endif

#ifndef FC_HEADER_PADDING_Y
#define FC_HEADER_PADDING_Y     10
#endif

#ifndef FC_STATUS_PADDING_Y
#define FC_STATUS_PADDING_Y     10
#endif

#ifndef FC_LINE_EXTRA
#define FC_LINE_EXTRA           2	//not used
#endif

#ifndef FC_FILE_TEXT_X
#define FC_FILE_TEXT_X          10	//distance to left side of text in filearea
#endif

#ifndef FC_INFO_TEXT_X
#define FC_INFO_TEXT_X          300	//distance to left side of file info in filearea
#endif

#ifndef FC_DEFAULT_HELP_TEXT
#define FC_DEFAULT_HELP_TEXT \
    "[q/Esc]: Cancel [Arrows]: Scroll [Enter]: Select [Click]: Move/Select"
#endif

// Redraw after a resize only once the size has not changed for this long
#ifndef FC_RESIZE_SETTLE_MS
#define FC_RESIZE_SETTLE_MS     80
#endif

// One directory entry. Type and size are filled in from the listing's type
// where possible, otherwise by stat() the first time they are needed, and
// then kept, so drawing and scrolling never touch the disk again.
typedef struct {
    char *name;
    signed char is_dir;     // 1 / 0, -1 = not known yet
    signed char stat_state; // 0 = not stat'ed yet, 1 = ok, -1 = stat failed
    long long size;
} FCEntry;

typedef struct {
    Display *dpy;
    Window win;
    GC gc;
    xbf_ctx *txt;           // xbmfont text context (one per X connection)
    Pixmap back_pixmap;
    Atom wm_delete_window;

    int width;
    int height;
    int line_height;
    int unit;               // text line height without spacing (13 = base size)

    char cwd[4096];
    FCEntry *files;         // grows as needed, no fixed limit
    int file_count;
    int file_cap;
    int selected;
    int scroll_offset;
    int visible_lines;

    // colors
    unsigned long header_bg;
    unsigned long header_fg;
    unsigned long list_bg;
    unsigned long list_fg;
    unsigned long list_sel_bg;
    unsigned long list_sel_fg;
    unsigned long status_bg;
    unsigned long status_fg;
    unsigned long sep_color;

    // configuration
    char title[256];
    char header_text[256];
    char filter_list[256];      // e.g. ".mid,.midi,.cmf" or "" for none
    FCMode mode;
    char help_text[256];

    // result
    char result_path[4096];
    int done;
    int canceled;
} FCContext;

static unsigned long fc_alloc_color(Display *dpy, int screen,
                                    const char *spec,
                                    unsigned long fallback);
static int compare_files(const void *a, const void *b);
static int matches_filter(FCContext *fc, const char *name, int is_dir);
static int fc_init(FCContext *fc, const char *start_path,
                   const char *title, const char *header_text,
                   const char *filter_ext, FCMode mode, const char *help_text);
static void fc_load_files(FCContext *fc, const char *path);
static void fc_draw(FCContext *fc);
static void fc_handle_key(FCContext *fc, XKeyEvent *ev);
static void fc_handle_click(FCContext *fc, XButtonEvent *ev);
static void fc_activate(FCContext *fc);
static void fc_run(FCContext *fc);
static void fc_cleanup(FCContext *fc);
static void fc_set_window_icon(Display *dpy, Window win);



static unsigned long fc_alloc_color(Display *dpy, int screen,
                                    const char *spec,
                                    unsigned long fallback)
{
    XColor color;
    Colormap cmap = DefaultColormap(dpy, screen);

    if (XParseColor(dpy, cmap, spec, &color) &&
        XAllocColor(dpy, cmap, &color)) {
        return color.pixel;
    }

    fprintf(stderr, "xfileselect: cannot allocate color %s\n", spec);
    return fallback;
}

static int compare_files(const void *a, const void *b) {
    const FCEntry *ea = a, *eb = b;
    // "." (folder mode only) first, then "..", then the rest by name
    int ra = strcmp(ea->name, ".") == 0 ? 0 : strcmp(ea->name, "..") == 0 ? 1 : 2;
    int rb = strcmp(eb->name, ".") == 0 ? 0 : strcmp(eb->name, "..") == 0 ? 1 : 2;
    if (ra != rb) return ra - rb;
    return strcoll(ea->name, eb->name);
}

static void fc_set_window_icon(Display *dpy, Window win) {
	unsigned long icon_data[] = {
    8, 8, // width, height
		0x00000000, 0xFFFFFFFF, 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0x00000000,
		0x00000000, 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xFFFFFFFF, 0x00000000,
		0x00000000, 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xFFFFFFFF, 0x00000000,
		0x00000000, 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xFFFFFFFF, 0x00000000,
		0x00000000, 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xFFFFFFFF, 0x00000000,
		0x00000000, 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xFFFFFFFF, 0x00000000,
		0x00000000, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0x00000000
	};
   
    int data_length = 2 + (8 * 8); // 2 (measure) + (width * height)

    Atom wm_icon = XInternAtom(dpy, "_NET_WM_ICON", False);
    Atom cardinal = XInternAtom(dpy, "CARDINAL", False);
    XChangeProperty(dpy, win, wm_icon, cardinal, 32, PropModeReplace, (unsigned char*)icon_data, data_length);
    XFlush(dpy); 
}

static int matches_filter(FCContext *fc, const char *name, int is_dir) {
    if (fc->filter_list[0] == '\0') return 1;
    if (is_dir) return 1;

    const char *ext = strrchr(name, '.');
    if (!ext) return 0;

    char buf[256];
    strncpy(buf, fc->filter_list, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    char *saveptr = NULL;
    char *tok = strtok_r(buf, ",", &saveptr);
    while (tok) {
        while (*tok == ' ' || *tok == '\t') tok++;
        if (*tok == '\0') {
            tok = strtok_r(NULL, ",", &saveptr);
            continue;
        }
        if (strcasecmp(ext, tok) == 0) return 1;
        tok = strtok_r(NULL, ",", &saveptr);
    }
    return 0;
}

static int fc_init(FCContext *fc, const char *start_path,
            const char *title, const char *header_text,
            const char *filter_ext, FCMode mode, const char *help_text)
{
    memset(fc, 0, sizeof(*fc));

    fc->dpy = XOpenDisplay(NULL);
    if (!fc->dpy) return -1;

    int screen = DefaultScreen(fc->dpy);

    {
        const xbf_font *f = fc_font ? fc_font : &FC_FONT;
        fc->unit = f->height * (fc_font ? fc_font_scale : FC_FONT_SCALE);
    }
    fc->width  = FCU(fc, FC_DEFAULT_WIDTH);
    fc->height = FCU(fc, FC_DEFAULT_HEIGHT);

    fc->win = XCreateSimpleWindow(fc->dpy,
                                  RootWindow(fc->dpy, screen),
                                  100, 100,
                                  fc->width, fc->height,
                                  1,
                                  BlackPixel(fc->dpy, screen),
                                  WhitePixel(fc->dpy, screen));
                                  
    fc->back_pixmap = XCreatePixmap(fc->dpy, fc->win,
                                fc->width, fc->height,
                                DefaultDepth(fc->dpy, screen));

    if (title) {
        strncpy(fc->title, title, sizeof(fc->title) - 1);
    } else {
        strncpy(fc->title, "Filechooser", sizeof(fc->title) - 1);
    }

    XStoreName(fc->dpy, fc->win, fc->title);
    XSetIconName(fc->dpy, fc->win, fc->title);

    XSelectInput(fc->dpy, fc->win,
                 ExposureMask | KeyPressMask |
                 ButtonPressMask | StructureNotifyMask);
    
    fc_set_window_icon(fc->dpy, fc->win);
    
    // --- NEW CODE: Tell X11 that we want to handle the close button (X) ourselves ---
	fc->wm_delete_window = XInternAtom(fc->dpy, "WM_DELETE_WINDOW", False);
	XSetWMProtocols(fc->dpy, fc->win, &fc->wm_delete_window, 1);

    fc->gc = XCreateGC(fc->dpy, fc->win, 0, NULL);

	fc->header_bg     = fc_alloc_color(fc->dpy, screen,
                             FC_HEADER_BG_COLOR,
                             WhitePixel(fc->dpy, screen));
	
	fc->header_fg     = fc_alloc_color(fc->dpy, screen,
                             FC_HEADER_FG_COLOR,
                             BlackPixel(fc->dpy, screen));
	
	fc->list_bg     = fc_alloc_color(fc->dpy, screen,
                             FC_LIST_BG_COLOR,
                             WhitePixel(fc->dpy, screen));
	
	fc->list_fg     = fc_alloc_color(fc->dpy, screen,
                             FC_LIST_FG_COLOR,
                             BlackPixel(fc->dpy, screen));

	fc->list_sel_bg     = fc_alloc_color(fc->dpy, screen,
                             FC_LIST_SEL_BG_COLOR,
                             BlackPixel(fc->dpy, screen));
	
	fc->list_sel_fg     = fc_alloc_color(fc->dpy, screen,
                             FC_LIST_SEL_FG_COLOR,
                             BlackPixel(fc->dpy, screen));
	
	fc->status_bg     = fc_alloc_color(fc->dpy, screen,
                             FC_STATUS_BG_COLOR,
                             BlackPixel(fc->dpy, screen));
	

	fc->status_fg     = fc_alloc_color(fc->dpy, screen,
                             FC_STATUS_FG_COLOR,
                             BlackPixel(fc->dpy, screen));

    fc->sep_color     = fc_alloc_color(fc->dpy, screen,
                             FC_SEPARATOR_COLOR,
                             WhitePixel(fc->dpy, screen));

    XSetWindowBackground(fc->dpy, fc->win, fc->list_bg);
                             
    XMapWindow(fc->dpy, fc->win);

    fc->txt = fc_font ? xbf_create(fc->dpy, fc->win, fc_font, fc_font_scale)
                      : xbf_create(fc->dpy, fc->win, &FC_FONT, FC_FONT_SCALE);
    if (!fc->txt) {
        fprintf(stderr, "xfileselect: could not upload the font\n");
        fc_cleanup(fc);
        return -1;
    }
    fc->line_height = xbf_line_height(fc->txt) + FCU(fc, 2);

    if (filter_ext) {
        strncpy(fc->filter_list, filter_ext, sizeof(fc->filter_list) - 1);
        fc->filter_list[sizeof(fc->filter_list) - 1] = '\0';
    } else {
        fc->filter_list[0] = '\0';
    }

    fc->mode = mode;

    if (header_text) {
        strncpy(fc->header_text, header_text, sizeof(fc->header_text) - 1);
        fc->header_text[sizeof(fc->header_text) - 1] = '\0';
    } else {
        fc->header_text[0] = '\0';
    }

    if (help_text) {
        strncpy(fc->help_text, help_text, sizeof(fc->help_text) - 1);
        fc->help_text[sizeof(fc->help_text) - 1] = '\0';
    } else {
        strncpy(fc->help_text, FC_DEFAULT_HELP_TEXT, sizeof(fc->help_text) - 1);
        fc->help_text[sizeof(fc->help_text) - 1] = '\0';
    }

    if (start_path) {
        if (chdir(start_path) != 0) {
            start_path = ".";
        }
    } else {
        start_path = ".";
    }

    if (!getcwd(fc->cwd, sizeof(fc->cwd))) {
        fc_cleanup(fc);
        return -1;
    }

    fc_load_files(fc, fc->cwd);
    fc->done = 0;
    fc->canceled = 0;
    fc->result_path[0] = '\0';

    return 0;
}

// dir + "/" + name into out; 0 if it fits, -1 if the path is too long
static int fc_join(char *out, size_t size, const char *dir, const char *name) {
    int n = snprintf(out, size, "%s/%s", dir, name);
    return (n < 0 || (size_t)n >= size) ? -1 : 0;
}

// ----------------------------
// Reading folders
// ----------------------------
// A 32-bit readdir() or stat() without large-file support fails with
// EOVERFLOW when an inode number does not fit in 32 bits, as on overlayfs
// (e.g. Bookworm Puppy), XFS or btrfs: the folder looks empty or ends early.
// uClibc built without UCLIBC_HAS_LFS has no 64-bit variant at all. So on
// Linux folders are read with the getdents64 system call (Linux 2.4 on),
// which always gives 64-bit inode numbers and the entry type, and a stat()
// that overflows is answered with open() (folder or not) and lseek() (size).
// The same approach as in tinyplayx; identifiers here are fc_ only, so a
// program that wraps opendir()/stat() itself before including this file
// still builds.

#define FC_DT_UNKNOWN   0
#define FC_DT_DIR       4
#define FC_DT_LNK       10

#if defined(__linux__) && defined(SYS_getdents64)
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif
typedef struct {
    int fd, pos, len;
    union { char buf[8192]; long long align; } u;
} FCDir;

static FCDir *fc_dir_open(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NONBLOCK);
    if (fd < 0) return NULL;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    FCDir *d = malloc(sizeof(*d));
    if (!d) { close(fd); return NULL; }
    d->fd = fd;
    d->pos = d->len = 0;
    return d;
}

// Next entry name (valid until the next call) and its FC_DT_* type
static const char *fc_dir_next(FCDir *d, int *type) {
    // struct linux_dirent64: u64 d_ino, s64 d_off, u16 d_reclen,
    // u8 d_type, char d_name[] (0-terminated)
    unsigned short reclen;
    const char *r;

    if (d->pos >= d->len) {
        long n = syscall(SYS_getdents64, d->fd, d->u.buf, sizeof(d->u.buf));
        if (n <= 0) return NULL;
        d->len = (int)n;
        d->pos = 0;
    }
    r = d->u.buf + d->pos;
    memcpy(&reclen, r + 16, sizeof(reclen));
    if (reclen < 20 || d->pos + reclen > d->len) { d->len = 0; return NULL; }
    d->pos += reclen;
    *type = (unsigned char)r[18];
    return r + 19;
}

static void fc_dir_close(FCDir *d) {
    close(d->fd);
    free(d);
}
#else
// Other systems: the C library
typedef DIR FCDir;

static FCDir *fc_dir_open(const char *path) { return opendir(path); }

static const char *fc_dir_next(FCDir *d, int *type) {
    struct dirent *e = readdir(d);
    if (!e) return NULL;
    *type = FC_DT_UNKNOWN;
#ifdef _DIRENT_HAVE_D_TYPE
    if (e->d_type == DT_DIR) *type = FC_DT_DIR;
    else if (e->d_type == DT_LNK) *type = FC_DT_LNK;
    else if (e->d_type != DT_UNKNOWN) *type = 8;   // some other known type
#endif
    return e->d_name;
}

static void fc_dir_close(FCDir *d) { closedir(d); }
#endif

// stat(), but an EOVERFLOW (inode number or size too big for a 32-bit
// struct stat) still tells folder from file, and the size where it fits
static int fc_stat(const char *path, struct stat *st) {
    int fd;
    off_t end;

    if (stat(path, st) == 0) return 0;
    if (errno != EOVERFLOW) return -1;

    memset(st, 0, sizeof(*st));
    if ((fd = open(path, O_RDONLY | O_DIRECTORY | O_NONBLOCK)) >= 0) {
        close(fd);
        st->st_mode = S_IFDIR | 0755;
        return 0;
    }
    if ((fd = open(path, O_RDONLY | O_NONBLOCK)) < 0) return -1;
    end = lseek(fd, 0, SEEK_END);
    close(fd);
    st->st_mode = S_IFREG | 0644;
    st->st_size = end > 0 ? end : 0;
    return 0;
}

// stat() an entry if that has not been done yet; caches type and size
static void fc_entry_stat(FCContext *fc, FCEntry *e) {
    if (e->stat_state != 0) return;

    char full[4096];
    struct stat st;
    if (fc_join(full, sizeof(full), fc->cwd, e->name) == 0 &&
        fc_stat(full, &st) == 0) {
        e->stat_state = 1;
        e->is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
        e->size = (long long)st.st_size;
    } else {
        e->stat_state = -1;
        if (e->is_dir < 0) e->is_dir = 0;
    }
}

static int fc_entry_is_dir(FCContext *fc, FCEntry *e) {
    if (e->is_dir < 0) fc_entry_stat(fc, e);
    return e->is_dir > 0;
}

static void fc_free_files(FCContext *fc) {
    for (int i = 0; i < fc->file_count; i++) free(fc->files[i].name);
    fc->file_count = 0;
}

static void fc_release_files(FCContext *fc) {
    fc_free_files(fc);
    free(fc->files);
    fc->files = NULL;
    fc->file_cap = 0;
}

static int fc_add_entry(FCContext *fc, const char *name, int is_dir) {
    if (fc->file_count == fc->file_cap) {
        int cap = fc->file_cap ? fc->file_cap * 2 : 256;
        FCEntry *f = realloc(fc->files, (size_t)cap * sizeof(*f));
        if (!f) return -1;
        fc->files = f;
        fc->file_cap = cap;
    }
    char *n = fc_strdup(name);
    if (!n) return -1;
    FCEntry *e = &fc->files[fc->file_count++];
    e->name = n;
    e->is_dir = (signed char)is_dir;
    e->stat_state = 0;
    e->size = 0;
    return 0;
}

static void fc_load_files(FCContext *fc, const char *path) {
    fc_free_files(fc);
    fc->selected = 0;
    fc->scroll_offset = 0;

    // In folder mode "." chooses the folder being shown
    if (fc->mode == FC_MODE_DIR)
        fc_add_entry(fc, ".", 1);
    fc_add_entry(fc, "..", 1);  // always there, also if the folder can't be read

    FCDir *dir = fc_dir_open(path);
    if (!dir) return;

    const char *name;
    int type;
    while ((name = fc_dir_next(dir, &type))) {
        if (name[0] == '.' && (name[1] == '\0' ||
                               (name[1] == '.' && name[2] == '\0')))
            continue;

        // The type usually comes with the folder listing itself, which costs
        // no disk access; only symlinks and file systems that do not fill
        // it in need a stat() to tell directories from files.
        int is_dir = -1;
        if (type == FC_DT_DIR) is_dir = 1;
        else if (type != FC_DT_UNKNOWN && type != FC_DT_LNK) is_dir = 0;
        if (fc_add_entry(fc, name, is_dir) != 0) break;

        // Only a filter needs the type now; without one, nothing is stat'ed
        // here at all - sizes are looked up for the rows that get drawn.
        if (fc->filter_list[0] != '\0') {
            FCEntry *e = &fc->files[fc->file_count - 1];
            if (!matches_filter(fc, e->name, fc_entry_is_dir(fc, e))) {
                free(e->name);
                fc->file_count--;
            }
        }
    }

    fc_dir_close(dir);
    qsort(fc->files, fc->file_count, sizeof(FCEntry), compare_files);
}

static void fc_draw(FCContext *fc) {
    //XClearWindow(fc->dpy, fc->win);
    Drawable d = fc->back_pixmap;

    // Fill background
    XSetForeground(fc->dpy, fc->gc, fc->list_bg);
    XFillRectangle(fc->dpy, d, fc->gc, 0, 0, fc->width, fc->height);
    

    int line_height = fc->line_height;
    int header_height = (fc->header_text[0] != '\0')
                      ? (line_height + FCU(fc, FC_HEADER_PADDING_Y))
                      : 0;
    int status_line_height = line_height + FCU(fc, FC_STATUS_PADDING_Y);

    int usable_height = fc->height - status_line_height - header_height;

    fc->visible_lines = usable_height / line_height;

    if (fc->file_count <= 0) {
        fc->scroll_offset = 0;
        fc->selected = 0;
    } else {
        if (fc->scroll_offset > fc->file_count - fc->visible_lines)
            fc->scroll_offset = fc->file_count - fc->visible_lines;
        if (fc->scroll_offset < 0)
            fc->scroll_offset = 0;
        if (fc->selected >= fc->file_count)
            fc->selected = fc->file_count - 1;
    }
    
    unsigned long sep_color = fc->sep_color;

    // Draw header (if any)
    if (header_height > 0) {
        XSetForeground(fc->dpy, fc->gc, fc->header_bg);
        XFillRectangle(fc->dpy, d, fc->gc,
                       0, 0, fc->width, header_height);
        xbf_draw_fit(fc->txt, d, FCU(fc, 10), line_height + FCU(fc, 2), fc->header_fg,
                     fc->header_text, fc->width - FCU(fc, 20), XBF_CUT_END);

        // Separator between header and file area
        XSetForeground(fc->dpy, fc->gc, sep_color);
        XFillRectangle(fc->dpy, d, fc->gc,
                       0, header_height - 1, fc->width, 1);           
    }

    int list_y_start = header_height;

    // Draw file list
    for (int i = 0; i < fc->visible_lines; i++) {
        int file_index = i + fc->scroll_offset;
        if (file_index >= fc->file_count) break;

        int y = list_y_start + (i + 1) * line_height;
        unsigned long fg;

        if (file_index == fc->selected) {
            XSetForeground(fc->dpy, fc->gc, fc->list_sel_bg);
            XFillRectangle(fc->dpy, d, fc->gc,
                           0, y - line_height + FCU(fc, 2), fc->width, line_height);
            fg = fc->list_sel_fg;
        } else {
            fg = fc->list_fg;
        }

        FCEntry *e = &fc->files[file_index];
        char info[64] = "";
        fc_entry_stat(fc, e);   // no-op after the first time
        if (fc->mode == FC_MODE_DIR && strcmp(e->name, ".") == 0) {
            snprintf(info, sizeof(info), "<choose this folder>");
        } else if (e->stat_state > 0) {
            if (e->is_dir) {
                snprintf(info, sizeof(info), "<DIR>");
            } else {
                snprintf(info, sizeof(info), "%lld bytes", e->size);
            }
        } else {
            snprintf(info, sizeof(info), "?");
        }

        // A long name is shortened in the middle, so its extension stays visible
        xbf_draw_fit(fc->txt, d, FCU(fc, FC_FILE_TEXT_X), y, fg, e->name,
                     FCU(fc, FC_INFO_TEXT_X - FC_FILE_TEXT_X) - xbf_char_width(fc->txt),
                     XBF_CUT_MIDDLE);
        xbf_draw_fit(fc->txt, d, FCU(fc, FC_INFO_TEXT_X), y, fg, info,
                     fc->width - FCU(fc, FC_INFO_TEXT_X + 4), XBF_CUT_END);
    }
    
    // Separator between file area and status
    int status_y = fc->height - status_line_height;
    XSetForeground(fc->dpy, fc->gc, sep_color);
    XFillRectangle(fc->dpy, d, fc->gc,
                   0, status_y - 1, fc->width, 1);

    // Draw status line
    XSetForeground(fc->dpy, fc->gc, fc->status_bg);
    XFillRectangle(fc->dpy, d, fc->gc,
                   0, status_y, fc->width, status_line_height);
    xbf_draw_fit(fc->txt, d, FCU(fc, 10), fc->height - FCU(fc, 6), fc->status_fg,
                 fc->help_text, fc->width - FCU(fc, 20), XBF_CUT_END);
                
    // Finally copy to window
    XCopyArea(fc->dpy, d, fc->win, fc->gc,
              0, 0, fc->width, fc->height, 0, 0);
    XFlush(fc->dpy);
}

// Enter or click on the selected entry: open a folder, or choose the entry
static void fc_activate(FCContext *fc) {
    if (fc->selected < 0 || fc->selected >= fc->file_count) return;

    FCEntry *e = &fc->files[fc->selected];
    char path[4096];

    if (fc->mode == FC_MODE_DIR && strcmp(e->name, ".") == 0) {
        strcpy(fc->result_path, fc->cwd);   // both are 4096 bytes
        fc->done = 1;
        fc->canceled = 0;
        return;
    }

    if (fc_join(path, sizeof(path), fc->cwd, e->name) != 0) return;   // too long

    if (fc_entry_is_dir(fc, e)) {
        if (chdir(path) == 0 && getcwd(fc->cwd, sizeof(fc->cwd)))
            fc_load_files(fc, fc->cwd);
    } else if (fc->mode == FC_MODE_FILE) {
        strcpy(fc->result_path, path);      // fits: same size as path
        fc->done = 1;
        fc->canceled = 0;
    }
}

static void fc_handle_key(FCContext *fc, XKeyEvent *ev) {
    KeySym key = XLookupKeysym(ev, 0);

    if (key == XK_q || key == XK_Escape) {
        fc->done = 1;
        fc->canceled = 1;
        return;
    }

    if (key == XK_Up) {
        if (fc->selected > 0) {
            fc->selected--;
            if (fc->selected < fc->scroll_offset) fc->scroll_offset--;
        }
    } else if (key == XK_Down) {
        if (fc->selected < fc->file_count - 1) {
            fc->selected++;
            if (fc->selected >= fc->scroll_offset + fc->visible_lines)
                fc->scroll_offset++;
        }
    } else if (key == XK_Return) {
        fc_activate(fc);
    }
}

static void fc_handle_click(FCContext *fc, XButtonEvent *ev) {
    int line_height = fc->line_height;
    int header_height = (fc->header_text[0] != '\0')
                      ? (line_height + FCU(fc, FC_HEADER_PADDING_Y))
                      : 0;
    int status_line_height = line_height + FCU(fc, FC_STATUS_PADDING_Y);

    int list_y_start = header_height;
    int usable_height = fc->height - status_line_height - header_height;
    int rows = usable_height / line_height;

    int y_rel = ev->y - list_y_start;
    if (y_rel < 0) return; // clicked in header

    int idx = y_rel / line_height;
    if (idx >= rows) return; // clicked in status

    int file_idx = idx + fc->scroll_offset;
    if (file_idx < 0 || file_idx >= fc->file_count) return;

    fc->selected = file_idx;
    fc_activate(fc);
}

// gettimeofday, not clock_gettime: that needs -lrt with older C libraries
static long long fc_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void fc_apply_size(FCContext *fc, int w, int h) {
    if (w == fc->width && h == fc->height && fc->back_pixmap) return;
    fc->width  = w;
    fc->height = h;
    if (fc->back_pixmap)
        XFreePixmap(fc->dpy, fc->back_pixmap);
    fc->back_pixmap = XCreatePixmap(fc->dpy, fc->win, fc->width, fc->height,
                                    DefaultDepth(fc->dpy, DefaultScreen(fc->dpy)));
}

// Events are handled in batches: everything already queued is processed first
// and the window is drawn once afterwards. While the window is being resized,
// the old picture is kept (exposed parts are just copied from the back buffer)
// and the real redraw happens when no new size has arrived for
// FC_RESIZE_SETTLE_MS.
static void fc_run(FCContext *fc) {
    int need_draw = 1;
    int resize_pending = 0, new_w = fc->width, new_h = fc->height;
    long long resize_deadline = 0;
    int xfd = ConnectionNumber(fc->dpy);

    XEvent ev;
    while (!fc->done) {
        if (XPending(fc->dpy) == 0) {
            if (resize_pending) {
                long long left = resize_deadline - fc_now_ms();
                if (left > FC_RESIZE_SETTLE_MS) left = 0;  // clock was set back
                if (left > 0) {
                    struct pollfd pfd = { xfd, POLLIN, 0 };
                    XFlush(fc->dpy);
                    // wake on the next event (e.g. a newer size) or when
                    // the size has settled; either way, look again
                    poll(&pfd, 1, (int)left);
                    continue;
                }
                fc_apply_size(fc, new_w, new_h);
                resize_pending = 0;
                need_draw = 1;
            }
            if (need_draw) {
                fc_draw(fc);
                need_draw = 0;
            }
        }

        XNextEvent(fc->dpy, &ev);

        switch (ev.type) {
        case ClientMessage:
            // the window's close button
            if ((Atom)ev.xclient.data.l[0] == fc->wm_delete_window) {
                fc->done = 1;
                fc->canceled = 1;
            }
            break;
        case Expose:
            // one redraw for the whole series of Expose events
            if (ev.xexpose.count != 0) break;
            if (resize_pending) {
                // cheap: show the last picture until the size has settled
                XCopyArea(fc->dpy, fc->back_pixmap, fc->win, fc->gc,
                          0, 0, fc->width, fc->height, 0, 0);
            } else {
                need_draw = 1;
            }
            break;
        case KeyPress:
            fc_handle_key(fc, &ev.xkey);
            need_draw = 1;
            break;
        case ButtonPress:
            if (ev.xbutton.button == Button1) {
                fc_handle_click(fc, &ev.xbutton);
            } else if (ev.xbutton.button == Button4) {
                if (fc->scroll_offset > 0) fc->scroll_offset--;
            } else if (ev.xbutton.button == Button5) {
                if (fc->scroll_offset < fc->file_count - fc->visible_lines)
                    fc->scroll_offset++;
            }
            need_draw = 1;
            break;
        case ConfigureNotify:
            // also sent when the window is only moved: ignore that
            if (ev.xconfigure.width == new_w &&
                ev.xconfigure.height == new_h)
                break;
            new_w = ev.xconfigure.width;
            new_h = ev.xconfigure.height;
            if (new_w == fc->width && new_h == fc->height) {
                resize_pending = 0;     // back to the size already drawn
            } else {
                resize_pending = 1;
                resize_deadline = fc_now_ms() + FC_RESIZE_SETTLE_MS;
            }
            break;
        }
    }
}

static void fc_cleanup(FCContext *fc) {
    fc_release_files(fc);

    if (!fc->dpy) return;
    if (fc->back_pixmap) {
		XFreePixmap(fc->dpy, fc->back_pixmap);
		fc->back_pixmap = None;
	}

    xbf_free(fc->txt);          // NULL-safe
    if (fc->gc) XFreeGC(fc->dpy, fc->gc);
    if (fc->win) XDestroyWindow(fc->dpy, fc->win);
    XCloseDisplay(fc->dpy);
    fc->dpy = NULL;
}

// Public API
void x11_filechooser_font(const xbf_font *font, int scale)
{
    fc_font = font;
    fc_font_scale = scale < 1 ? 1 : scale;
}

char *x11_filechooser(const char *start_path,
                      const char *title,
                      const char *header_text,
                      const char *filter_ext,
                      FCMode mode,
                      const char *help_text)
{
    FCContext fc;
    if (fc_init(&fc, start_path, title, header_text,
                filter_ext, mode, help_text) != 0) {
        return NULL;
    }

    fc_run(&fc);

    char *result = NULL;
    if (!fc.canceled && fc.result_path[0] != '\0') {
        result = fc_strdup(fc.result_path);
    }

    fc_cleanup(&fc);
    return result;
}

#ifdef STANDALONE
int main(void) {
    char *path = x11_filechooser(
        NULL,
        "Filemanager",
        "Select a file",      // header_text
        NULL,
        FC_MODE_FILE,
        NULL
    );
    if (path) {
        printf("Selected file: %s\n", path);
        free(path);
    } else {
        printf("No file selected.\n");
    }
    return 0;
}
#endif

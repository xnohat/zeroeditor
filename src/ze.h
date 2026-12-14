/* zeroeditor - small text editor for the M5Stack CardputerZero (and any VT100 terminal) */
#ifndef ZE_H
#define ZE_H
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <regex.h>
#include <sys/types.h>
#include <sys/stat.h>

#define ZE_VERSION "0.5.1"

/* ---- keys ---- */
enum {
    K_TAB = 9, K_ENTER = 13, K_ESC = 27, K_BS = 127,
    K_UP = 0x110000, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_PGUP, K_PGDN, K_INS, K_DEL,
    K_F1, K_F2, K_F3, K_F4, K_F5, K_F6, K_F7, K_F8, K_F9, K_F10, K_F11, K_F12,
    K_PASTE, K_RESIZE, K_HUP, K_IDLE,
};
#define KM_SHIFT 0x1000000
#define KM_ALT   0x2000000
#define KM_CTRL  0x4000000
#define KEY(k)   ((k) & 0xFFFFFF)
#define CTRL(c)  ((c) & 0x1f)

/* ---- buffer ---- */
typedef struct { char *s; int len, cap; } Line;     /* s[len] is always 0 */

typedef struct {
    char type;              /* 'i' text was inserted, 'd' text was deleted */
    int y, x, len;
    char *text;
    unsigned group, id;
    int cy, cx;             /* cursor before the change */
} Undo;

typedef struct { Undo *v; int n, cap; } UStack;

typedef struct Buf {
    Line *ln; int n, cap;
    char *path;                     /* NULL: untitled */
    int crlf, eol;                  /* CRLF endings; file ends with a newline */
    unsigned saved_id;
    struct timespec mtime; int have_mtime;
    int cy, cx, want;               /* cursor line, byte offset; wanted column for up/down (-1: none) */
    int top, topsub, left;          /* first visible line, its first visible wrapped row, horizontal scroll */
    int sel, sy, sx;                /* selection: 0 none, 1 shift-select, 2 mark mode; anchor */
    int lang, iw, expand, wrap;     /* syntax, indent width, indent with spaces, soft wrap */
    UStack un, re;
    unsigned group; int lastkind;
    unsigned char *st; int stcap, stvalid;   /* highlighter state at end of each line */
    char run[256];
    unsigned ver;                   /* bumped by every change to the text */
    unsigned txt_gen, txt_ver, undo_gen, undo_ver;   /* session snapshot files and the ver they hold */
    char *pack; size_t packn;       /* tab not on screen: whole text in one block, ln == NULL (buf_sleep) */
} Buf;

/* highlight classes */
enum { H_NORM, H_CMT, H_STR, H_NUM, H_KW, H_TYPE, H_PRE, H_FUNC, H_CONST, H_HEAD, H_EMPH,
       H_LINK, H_CODE, H_ADD, H_DEL, H_HUNK, H_KEY, H_TAG, H_ATTR, H_VAR, H_BAD, H_COUNT };

typedef struct {
    const char *name, *match, *kw, *types, *consts;
    const char *lc, *bs, *be;      /* line comment, block comment start/end */
    int f, mode;
    const char *run;
} Lang;
enum { F_DQ = 1, F_SQ = 2, F_BT = 4, F_TRIPLE = 8, F_PRE = 16, F_VAR = 32, F_NUM = 64, F_FUNC = 128,
       F_KEY = 256, F_AT = 512, F_SHC = 1024 };
enum { M_CODE, M_MD, M_DIFF, M_INI, M_HTML };
extern const Lang langs[];
extern const int nlangs;

/* globals (main.c) */
extern Buf **B;
extern int nb, cb, R, C;
/* zeroterm text zoom: rows above Z.top and the last Z.bot rows keep the small font and are CW
   cells wide; the rows between use a bigger font and are C cells wide */
extern int CW, PR, dbl;     /* PR: rows of the real screen; dbl: VT100 double-size text rows */
extern struct Zoom { int on, top, bot, n, bc, br, cols, rows; } Z;
int chrome_w(int row);
int in_zeroterm(void);
extern struct Cfg { int tabw, numbers, wrap, autoindent, session, menubar, textsize, bigtext; } cfg;
extern char msg[256]; extern int msg_err;
#define CB (B[cb])

/* util / buffer (buf.c) */
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, int n);
int u8_dec(const char *s, int n, uint32_t *cp);     /* returns bytes used; cp = 0xFFFFFFFF for a bad byte */
int u8_enc(uint32_t c, char *o);
int u8_next(const char *s, int len, int i);
int u8_prev(const char *s, int i);
int cwidth(uint32_t c);
int chw(uint32_t cp, int col);                       /* cells for cp at column col (tabs!) */
int strwidth(const char *s);
void line_set(Line *l, const char *s, int n);
Buf *buf_new(void);
void buf_free(Buf *b);
int buf_load(Buf *b, const char *path);               /* 0 ok, 1 new file, -1 error (errno) */
int buf_write(Buf *b, const char *path);              /* 0 ok, else errno */
int buf_write_fd(Buf *b, int fd);
void buf_insert(Buf *b, int y, int x, const char *s, int n, int *ey, int *ex);
char *buf_delete(Buf *b, int y1, int x1, int y2, int x2, int *outn);
char *buf_text(Buf *b, int y1, int x1, int y2, int x2, int *outn);
int buf_undo(Buf *b);
int buf_redo(Buf *b);
int buf_dirty(Buf *b);
void buf_mark_saved(Buf *b);
void buf_begin(Buf *b, int kind);
void buf_touch(Buf *b, int y);
void buf_guess_indent(Buf *b);
void buf_set_text(Buf *b, const char *s, size_t n);
void buf_ids_seen(unsigned id, unsigned group);
void buf_sleep(Buf *b);
void buf_wake(Buf *b);

/* syntax (syntax.c) */
int lang_detect(const char *path, const char *first);
int hl_line(Buf *b, int y, int st, unsigned char *out);
void hl_states(Buf *b, int upto);

/* drawing (draw.c) */
typedef struct { char *s; int n, cap; } Abuf;
void ab_add(Abuf *a, const char *s, int n);
void ab_str(Abuf *a, const char *s);
void ab_fmt(Abuf *a, const char *fmt, ...);
int ab_trunc(Abuf *a, const char *s, int maxw);
void scr_invalidate(void);
void scr_begin(void);
void scr_row(int r, Abuf *a);
void scr_end(int cy, int cx);
void scr_put(int r, int c, Abuf *a);
void sgr_hl(Abuf *a, int cls, int bg256);
extern int ui_y0, ui_x0;
void ui_layout(void);
int text_h(void);
int text_w(Buf *b);
int gutter_w(Buf *b);
int layout(Buf *b, int y, int W);
extern int *rs;
int cur_row(int x, int cnt);
int vcol(Line *l, int from, int to);
int byte_at_col(Line *l, int from, int to, int col, int last);
void scroll_fix(Buf *b);
void set_top_row(Buf *b, int row);
int cursor_screen_row(Buf *b);
void draw(void);

/* prompt state, drawn by draw() */
extern struct Prompt { int active; const char *label; char buf[512]; int len, cur, fresh, bad; } P;

/* search (main.c) */
extern int s_show, s_ok;
extern regex_t s_re;
int s_match(Line *l, int from, regmatch_t *m);

/* ui.c */
typedef struct { char *text; const char *hint; int tag; } Item;
enum { PK_UP = 1, PK_NEW = 2, PK_NOFILTER = 4, PK_VIEW = 8 };
int prompt(const char *label, char *out, int cap, int (*cb)(int key));
int ask(const char *q, const char *choices);
int pick(const char *title, Item *it, int n, int sel, char *filter, int flags, const char *hints);
char *browse(const char *dir);
const char *start_dir(void);
void set_msg(int err, const char *fmt, ...);

/* panel.c: files panel on the left */
int panel_shown(void);
int panel_focused(void);
int panel_w(void);
void panel_row(Abuf *a, int r, int H);
int panel_key(int k);                  /* 1: handled */
void panel_toggle(void);
void panel_show(int on);
void panel_focus(int on);
void panel_set_dir(const char *dir, int refresh);
const char *panel_dir(void);
void panel_refresh(void);
int panel_is_shown_cfg(void);

/* menu (main.c) */
int menu_active(void);
void menubar_row(Abuf *a);
void tabs_row(Abuf *a);
void menu_overlay(void);

/* session.c */
extern int sess_on;
int session_init(const char *statedir);
int session_load(int *unsaved);
void session_write(void);

/* main.c */
int getkey(void);
int getkey_wait(int ms);
void mkdirs(const char *file);
void buf_setup(Buf *b);
int add_buf(Buf *b);
int open_file(const char *path, int line, int col);

/* md.c */
void md_view(Buf *b);
void clampc(Buf *b);
void center(Buf *b);
int prompt_paste(int k, char *o, int cap);
void term_raw(void);
void term_restore(void);
void get_size(void);
extern volatile int g_hup;

#endif

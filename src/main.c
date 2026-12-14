/* zeroeditor: terminal, keys, commands */
#include "ze.h"
#include <malloc.h>
#include <termios.h>
#include <signal.h>
#include <poll.h>
#include <fcntl.h>
#include <ctype.h>
#include <limits.h>
#include <locale.h>
#include <wctype.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

Buf **B;
int nb, cb, R = 24, C = 80, CW = 80, PR = 24, dbl;
struct Zoom Z;
struct Cfg cfg = { 4, 1, 2, 1, 1, 1, 1 }; /* tab width, line numbers, wrap (0 off, 1 on, 2 auto), autoindent, session, top bar, text size steps */
char msg[256];
int msg_err;
volatile int g_hup;
static volatile int g_winch;
int bracket_target(Buf *b, int *y, int *x);

/* ---- terminal ---- */
static struct termios orig;
static int raw_on, have_orig;

static void cfg_save(void);
static void wr(const char *s) { if (write(1, s, strlen(s)) < 0) {} }

/* ask zeroterm to draw the text rows cfg.textsize fonts bigger than the menu/tabs/status rows;
   it answers with ESC ] 7770;zoom;N;COLS;ROWS;TERMCOLS;TERMROWS BEL (read in getkey) */
int in_zeroterm(void) { const char *z = getenv("ZEROTERM"); return z && *z; }

static void zoom_request(int n)
{
    if (!in_zeroterm()) return;
    char m[64];
    Z.top = cfg.menubar ? 2 : 0;
    Z.bot = 1;
    snprintf(m, sizeof m, "\033]7770;zoom;%d;%d;%d\007", Z.top, Z.bot, n < 0 ? 0 : n);
    wr(m);
}

int chrome_w(int row) { return C != CW && (row < Z.top || row >= R - Z.bot) ? CW : C; }

void term_raw(void)
{
    if (!have_orig) { tcgetattr(0, &orig); have_orig = 1; }
    struct termios t = orig;
    t.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    t.c_oflag &= ~OPOST;
    t.c_cflag |= CS8;
    t.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSADRAIN, &t);
    wr("\033[?1049h\033[?2004h\033[?7l\033[H\033[2J");
    zoom_request(cfg.textsize);
    raw_on = 1;
    scr_invalidate();
}

void term_restore(void)
{
    if (!raw_on) return;
    wr("\033[0m\033[?2004l\033[?7h\033[?25h\033[?1049l");
    tcsetattr(0, TCSADRAIN, &orig);
    raw_on = 0;
}

void get_size(void)
{
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) { CW = ws.ws_col; R = ws.ws_row; }
    if (R < 3) R = 3;
    if (CW < 16) CW = 16;
    PR = R;
    /* other terminals: VT100 double-width/height lines (ESC # 3 / # 4) for the text rows */
    dbl = cfg.bigtext && !in_zeroterm() && CW >= 40 && R >= (cfg.menubar ? 9 : 7);
    if (dbl) {
        Z.top = cfg.menubar ? 2 : 0;
        Z.bot = 1;
        C = CW / 2;
        R = Z.top + (PR - Z.top - Z.bot) / 2 + Z.bot;
        return;
    }
    /* the zoom answer is for this exact size; after any other resize the plain grid is back */
    C = Z.on && Z.cols == CW && Z.rows == R && Z.bc >= 16 ? Z.bc : CW;
}

static void on_sig(int s)
{
    if (s == SIGWINCH) g_winch = 1;
    else g_hup = 1;
}

/* ---- keys ---- */
static unsigned char ib[4096];
static int ibn, ibp;
static char *pastebuf;
static int pastelen;

static int rd(int ms)
{
    if (ibp < ibn) return ib[ibp++];
    struct pollfd p = { 0, POLLIN, 0 };
    int r = poll(&p, 1, ms);
    if (r < 0) return -2;
    if (r == 0) return -1;
    int n = read(0, ib, sizeof ib);
    if (n < 0) return -2;
    if (n == 0) { g_hup = 1; return -2; }
    ibn = n;
    ibp = 0;
    return ib[ibp++];
}

static int utf8_rest(int c)
{
    int k = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    char t[4] = { (char)c };
    for (int i = 1; i <= k; i++) {
        int d = rd(50);
        if (d < 0) return 0xFFFD;
        t[i] = d;
    }
    uint32_t cp;
    u8_dec(t, k + 1, &cp);
    return cp == 0xFFFFFFFF ? 0xFFFD : (int)cp;
}

static void read_paste(void)
{
    int cap = 4096;
    pastelen = 0;
    pastebuf = xrealloc(pastebuf, cap);
    static const char end[] = "\033[201~";
    for (;;) {
        int c = rd(2000);
        if (c < 0) break;
        if (pastelen + 1 >= cap) pastebuf = xrealloc(pastebuf, cap *= 2);
        pastebuf[pastelen++] = c;
        if (pastelen >= 6 && !memcmp(pastebuf + pastelen - 6, end, 6)) { pastelen -= 6; break; }
    }
    /* CRLF / CR -> LF */
    int o = 0;
    for (int i = 0; i < pastelen; i++) {
        if (pastebuf[i] == '\r') { pastebuf[o++] = '\n'; if (i + 1 < pastelen && pastebuf[i + 1] == '\n') i++; }
        else pastebuf[o++] = pastebuf[i];
    }
    pastelen = o;
    pastebuf[o] = 0;
}

static int csi_key(int p0, int p1, int f)
{
    int m = p1 > 1 ? p1 - 1 : 0, mods = (m & 1 ? KM_SHIFT : 0) | (m & 2 ? KM_ALT : 0) | (m & 4 ? KM_CTRL : 0);
    int k = 0;
    switch (f) {
    case 'A': k = K_UP; break;    case 'B': k = K_DOWN; break;
    case 'C': k = K_RIGHT; break; case 'D': k = K_LEFT; break;
    case 'H': k = K_HOME; break;  case 'F': k = K_END; break;
    case 'P': k = K_F1; break;    case 'Q': k = K_F2; break;
    case 'R': k = K_F3; break;    case 'S': k = K_F4; break;
    case 'Z': return KM_SHIFT | K_TAB;
    case '~':
        switch (p0) {
        case 1: case 7: k = K_HOME; break;
        case 4: case 8: k = K_END; break;
        case 2: k = K_INS; break;  case 3: k = K_DEL; break;
        case 5: k = K_PGUP; break; case 6: k = K_PGDN; break;
        case 11: case 12: case 13: case 14: k = K_F1 + p0 - 11; break;
        case 15: k = K_F5; break;
        case 17: case 18: case 19: case 20: case 21: k = K_F6 + p0 - 17; break;
        case 23: case 24: k = K_F11 + p0 - 23; break;
        default: return -1;
        }
        break;
    default: return -1;
    }
    return k | mods;
}

int getkey(void) { return getkey_wait(-1); }

/* like getkey, but K_IDLE if no key comes within ms */
int getkey_wait(int ms)
{
    for (;;) {
        if (g_hup) return K_HUP;
        if (g_winch) { g_winch = 0; return K_RESIZE; }
        int c = rd(ms);
        if (c == -1 && ms >= 0) return K_IDLE;
        if (c < 0) continue;
        if (c == 27) {
            int d = rd(40);
            if (d < 0) return K_ESC;
            if (d == '[') {
                int p[4] = { 0, 0, 0, 0 }, np = 0, f;
                for (;;) {
                    f = rd(50);
                    if (f < 0) return K_ESC;
                    if (f >= '0' && f <= '9') p[np] = p[np] * 10 + f - '0';
                    else if (f == ';') { if (np < 3) np++; }
                    else if (f >= 0x40 && f <= 0x7E) break;
                }
                if (f == '~' && p[0] == 200) { read_paste(); return K_PASTE; }
                if (f == '~' && p[0] == 27 && np >= 2 && p[2] > 32 && p[2] < 127) {
                    int m = p[1] > 1 ? p[1] - 1 : 0;
                    return (m & 4 ? KM_CTRL : 0) | (m & 2 ? KM_ALT : 0) | p[2];
                }
                int k = csi_key(p[0], p[1], f);
                if (k < 0) continue;
                return k;
            }
            if (d == 'O') {
                int f = rd(50);
                if (f < 0) return KM_ALT | 'O';
                int k = csi_key(0, 0, f);
                if (k < 0) continue;
                return k;
            }
            if (d == ']') {     /* zeroterm's zoom answer (Alt+] typed by hand is never followed by 7770;) */
                int e = rd(40);
                if (e == '7') {
                    char o[80];
                    int n = 0;
                    o[n++] = '7';
                    while ((e = rd(100)) >= 0 && e != 7 && e != 27 && n < 79) o[n++] = e;
                    o[n] = 0;
                    struct Zoom z = { 1 };
                    if (sscanf(o, "7770;zoom;%d;%d;%d;%d;%d", &z.n, &z.bc, &z.br, &z.cols, &z.rows) == 5) {
                        z.top = Z.top; z.bot = Z.bot;
                        Z = z;
                        if (z.n != cfg.textsize) { cfg.textsize = z.n; cfg_save(); set_msg(0, "Text size %d (%d columns)", z.n, z.bc); }
                        get_size();
                        return K_RESIZE;
                    }
                    continue;
                }
                if (e >= 0) ibp--;
                return KM_ALT | ']';
            }
            if (d == 27) return K_ESC;
            if (d < 32 && d != '\r' && d != 8) { ibp--; return K_ESC; }   /* Esc quickly followed by Ctrl+key */
            if (d == 127 || d == 8) return KM_ALT | K_BS;
            if (d == '\r') return KM_ALT | K_ENTER;
            if (d >= 0x80) d = utf8_rest(d);
            return KM_ALT | d;
        }
        if (c == 127 || c == 8) return K_BS;
        if (c == '\r' || c == '\n') return K_ENTER;
        if (c < 0x80) return c;
        return utf8_rest(c);
    }
}

/* ---- clipboard: internal, plus zeroterm's (ztcopy/ztpaste) or OSC 52 ---- */
static char *clip;
static int cliplen, clip_line;
static int use_zt = -1;

static int zt_ok(void)
{
    if (use_zt < 0) use_zt = !access("/usr/bin/ztcopy", X_OK) && !access("/usr/bin/ztpaste", X_OK);
    return use_zt;
}

static void b64(Abuf *a, const unsigned char *s, int n)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < n; i += 3) {
        unsigned v = s[i] << 16 | (i + 1 < n ? s[i + 1] << 8 : 0) | (i + 2 < n ? s[i + 2] : 0);
        char o[4] = { t[v >> 18], t[v >> 12 & 63], i + 1 < n ? t[v >> 6 & 63] : '=', i + 2 < n ? t[v & 63] : '=' };
        ab_add(a, o, 4);
    }
}

static void clip_set(const char *s, int n, int line)
{
    free(clip);
    clip = xstrndup(s, n);
    cliplen = n;
    clip_line = line;
    if (zt_ok()) {
        FILE *f = popen("ztcopy 2>/dev/null", "w");
        if (f) { fwrite(s, 1, n, f); pclose(f); }
    } else if (n < 100000) {
        Abuf a = { 0 };
        ab_str(&a, "\033]52;c;");
        b64(&a, (const unsigned char *)s, n);
        ab_str(&a, "\a");
        if (write(1, a.s, a.n) < 0) {}
        free(a.s);
    }
}

/* returns malloc'd text of the clipboard */
static char *clip_get(int *n, int *line)
{
    *line = 0;
    if (zt_ok()) {
        FILE *f = popen("ztpaste 2>/dev/null", "r");
        if (f) {
            Abuf a = { 0 };
            char t[4096];
            size_t k;
            while ((k = fread(t, 1, sizeof t, f)) > 0) ab_add(&a, t, k);
            pclose(f);
            if (a.n) {
                if (clip && a.n == cliplen && !memcmp(a.s, clip, cliplen)) *line = clip_line;
                *n = a.n;
                return a.s;
            }
            free(a.s);
        }
    }
    if (!clip) { *n = 0; return xstrdup(""); }
    *n = cliplen;
    *line = clip_line;
    return xstrndup(clip, cliplen);
}

/* text for a paste key inside the prompt (first line only) */
int prompt_paste(int k, char *o, int cap)
{
    char *s;
    int n, line;
    if (k == K_PASTE) s = xstrndup(pastebuf ? pastebuf : "", pastelen);
    else s = clip_get(&n, &line);
    int i = 0;
    while (s[i] && s[i] != '\n' && s[i] != '\r' && i < cap - 1) { o[i] = s[i]; i++; }
    o[i] = 0;
    free(s);
    return i;
}

/* ---- settings and remembered cursor positions ---- */
static char cfgpath[PATH_MAX], pospath[PATH_MAX], statedir[PATH_MAX];

static void paths_init(void)
{
    const char *h = getenv("HOME") ? getenv("HOME") : "/tmp";
    const char *x = getenv("XDG_CONFIG_HOME");
    if (x && *x) snprintf(cfgpath, sizeof cfgpath, "%s/zeroeditor/config", x);
    else snprintf(cfgpath, sizeof cfgpath, "%s/.config/zeroeditor/config", h);
    x = getenv("XDG_STATE_HOME");
    if (x && *x) snprintf(statedir, sizeof statedir, "%s/zeroeditor", x);
    else snprintf(statedir, sizeof statedir, "%s/.local/state/zeroeditor", h);
    snprintf(pospath, sizeof pospath, "%s/positions", statedir);
}

void mkdirs(const char *file)
{
    char t[PATH_MAX];
    snprintf(t, sizeof t, "%s", file);
    for (char *p = t + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(t, 0755); *p = '/'; }
}

static void cfg_load(void)
{
    FILE *f = fopen(cfgpath, "r");
    if (!f) return;
    char l[256], v[200];
    int n;
    while (fgets(l, sizeof l, f)) {
        if (sscanf(l, " tabwidth = %d", &n) == 1 && n >= 1 && n <= 16) cfg.tabw = n;
        else if (sscanf(l, " numbers = %d", &n) == 1) cfg.numbers = !!n;
        else if (sscanf(l, " autoindent = %d", &n) == 1) cfg.autoindent = !!n;
        else if (sscanf(l, " session = %d", &n) == 1) cfg.session = !!n;
        else if (sscanf(l, " topbar = %d", &n) == 1) cfg.menubar = !!n;
        else if (sscanf(l, " textsize = %d", &n) == 1 && n >= 0 && n < 8) cfg.textsize = n;
        else if (sscanf(l, " bigtext = %d", &n) == 1) cfg.bigtext = !!n;
        else if (sscanf(l, " wrap = %199s", v) == 1) cfg.wrap = !strcmp(v, "on") ? 1 : !strcmp(v, "off") ? 0 : 2;
    }
    fclose(f);
}

static void cfg_save(void)
{
    mkdirs(cfgpath);
    FILE *f = fopen(cfgpath, "w");
    if (!f) return;
    fprintf(f, "# zeroeditor settings\ntabwidth = %d\nnumbers = %d\nautoindent = %d\nwrap = %s\n"
            "# keep open files and unsaved changes for the next start\nsession = %d\n"
            "# tabs + menu row at the top (F10 opens the menu either way)\ntopbar = %d\n"
            "# text rows this many font sizes bigger than the menus (zeroterm, Ctrl+1 / Ctrl+2)\ntextsize = %d\n"
            "# other terminals: double-size text rows (VT100 ESC # 3/4; xterm, Konsole, Windows Terminal, GNOME)\nbigtext = %d\n",
            cfg.tabw, cfg.numbers, cfg.autoindent, cfg.wrap == 1 ? "on" : cfg.wrap == 0 ? "off" : "auto", cfg.session, cfg.menubar, cfg.textsize, cfg.bigtext);
    fclose(f);
}

typedef struct { char *path; int y, x; } Pos;
static Pos *pos;
static int npos;

static void pos_load(void)
{
    FILE *f = fopen(pospath, "r");
    if (!f) return;
    char l[PATH_MAX + 64];
    while (fgets(l, sizeof l, f)) {
        int y, x, o;
        if (sscanf(l, "%d %d %n", &y, &x, &o) < 2) continue;
        l[strcspn(l, "\n")] = 0;
        pos = xrealloc(pos, (npos + 1) * sizeof(Pos));
        pos[npos++] = (Pos){ xstrdup(l + o), y, x };
    }
    fclose(f);
}

static void pos_remember(Buf *b)
{
    if (!b->path || b->path[0] != '/') return;
    for (int i = 0; i < npos; i++)
        if (!strcmp(pos[i].path, b->path)) {
            free(pos[i].path);
            memmove(pos + i, pos + i + 1, (npos - i - 1) * sizeof(Pos));
            npos--;
            break;
        }
    if (npos >= 300) { free(pos[0].path); memmove(pos, pos + 1, (npos - 1) * sizeof(Pos)); npos--; }
    pos = xrealloc(pos, (npos + 1) * sizeof(Pos));
    pos[npos++] = (Pos){ xstrdup(b->path), b->cy, b->cx };
}

static void pos_save(void)
{
    if (!npos) return;
    mkdirs(pospath);
    char tmp[PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", pospath);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    for (int i = 0; i < npos; i++) fprintf(f, "%d %d %s\n", pos[i].y, pos[i].x, pos[i].path);
    fclose(f);
    rename(tmp, pospath);
}

/* ---- helpers ---- */
void clampc(Buf *b)
{
    buf_wake(b);
    if (b->cy >= b->n) b->cy = b->n - 1;
    if (b->cy < 0) b->cy = 0;
    if (b->cx > b->ln[b->cy].len) b->cx = b->ln[b->cy].len;
    if (b->cx < 0) b->cx = 0;
}

static int has_sel(Buf *b) { return b->sel && (b->sy != b->cy || b->sx != b->cx); }

static void sel_range(Buf *b, int *y1, int *x1, int *y2, int *x2)
{
    if (b->sy < b->cy || (b->sy == b->cy && b->sx < b->cx)) { *y1 = b->sy; *x1 = b->sx; *y2 = b->cy; *x2 = b->cx; }
    else { *y1 = b->cy; *x1 = b->cx; *y2 = b->sy; *x2 = b->sx; }
}

/* lines touched by the selection (or the cursor line) */
static void sel_lines(Buf *b, int *y1, int *y2)
{
    if (!has_sel(b)) { *y1 = *y2 = b->cy; return; }
    int x1, x2;
    sel_range(b, y1, &x1, y2, &x2);
    if (x2 == 0 && *y2 > *y1) (*y2)--;
}

static void del_sel(Buf *b)
{
    int y1, x1, y2, x2;
    sel_range(b, &y1, &x1, &y2, &x2);
    free(buf_delete(b, y1, x1, y2, x2, NULL));
    b->cy = y1; b->cx = x1;
    b->sel = 0;
}

static void ins(Buf *b, const char *s, int n)
{
    int ey, ex;
    buf_insert(b, b->cy, b->cx, s, n, &ey, &ex);
    b->cy = ey; b->cx = ex;
}

static int indent_of(Line *l)
{
    int i = 0;
    while (i < l->len && (l->s[i] == ' ' || l->s[i] == '\t')) i++;
    return i;
}

static void indent_unit(Buf *b, char *o, int col)
{
    if (!b->expand) { strcpy(o, "\t"); return; }
    int n = b->iw - col % b->iw;
    memset(o, ' ', n);
    o[n] = 0;
}

static const char *bname(Buf *b)
{
    if (!b->path) return "untitled";
    const char *s = strrchr(b->path, '/');
    return s ? s + 1 : b->path;
}

void center(Buf *b) { ui_layout(); set_top_row(b, text_h() / 2); }

static void ensure_visible_centered(Buf *b)
{
    int r = cursor_screen_row(b);
    if (r < 0 || r >= text_h()) center(b);
}

static int isword(int c) { return isalnum(c) || c == '_' || c >= 0x80; }

/* ---- buffers ---- */
void buf_setup(Buf *b)
{
    b->lang = lang_detect(b->path, b->ln[0].s);
    const char *nm = langs[b->lang].name;
    b->expand = !(!strcmp(nm, "Makefile") || !strcmp(nm, "Go"));
    b->iw = b->expand ? (!strcmp(nm, "JSON") || !strcmp(nm, "HTML") || !strcmp(nm, "Config") ? 2 : 4) : cfg.tabw;
    buf_guess_indent(b);
    b->wrap = cfg.wrap == 2 ? (langs[b->lang].mode == M_MD || b->lang == 0) : cfg.wrap;
    b->stvalid = 0;
}

int add_buf(Buf *b)
{
    for (int i = 0; i < nb; i++) buf_sleep(B[i]);     /* pack the others first: their freed lines get reused */
    B = xrealloc(B, (nb + 1) * sizeof(Buf *));
    B[nb] = b;
    return nb++;
}

static char *abspath(const char *p)
{
    char t[PATH_MAX * 2], cwd[PATH_MAX];
    if (p[0] == '/') return xstrdup(p);
    if (!getcwd(cwd, sizeof cwd)) return xstrdup(p);
    snprintf(t, sizeof t, "%s/%s", cwd, p);
    char r[PATH_MAX];
    /* tidy "./" and "dir/../" when the file exists */
    if (realpath(t, r)) return xstrdup(r);
    return xstrdup(t);
}

int open_file(const char *path, int line, int col)
{
    char *ap = abspath(path);
    for (int i = 0; i < nb; i++)
        if (B[i]->path && !strcmp(B[i]->path, ap)) {
            free(ap);
            cb = i;
            if (line > 0) { B[i]->cy = line - 1; B[i]->cx = 0; clampc(B[i]); center(B[i]); }
            return 1;
        }
    Buf *b = buf_new();
    int r = buf_load(b, ap);
    if (r < 0) {
        set_msg(1, "%s: %s", path, strerror(errno));
        buf_free(b);
        free(ap);
        return 0;
    }
    b->path = ap;
    buf_setup(b);
    if (r == 1) set_msg(0, "New file: %s", bname(b));
    else set_msg(0, "%s  %d lines%s", bname(b), b->n, b->crlf ? "  CRLF" : "");
    if (line > 0) { b->cy = line - 1; b->cx = 0; if (col > 0) b->cx = col - 1; }
    else
        for (int i = npos - 1; i >= 0; i--)
            if (!strcmp(pos[i].path, ap)) { b->cy = pos[i].y; b->cx = pos[i].x; break; }
    clampc(b);
    /* replace an untouched empty untitled buffer */
    if (nb && !CB->path && !buf_dirty(CB) && CB->n == 1 && (CB->pack ? !CB->packn : !CB->ln[0].len)) {
        buf_free(CB);
        B[cb] = b;
    } else cb = add_buf(b);
    b->top = 0;
    center(b);
    return 1;
}

static int save_buf(Buf *b, int force);

/* ask to save a modified buffer; returns 0 if the user cancelled */
static int confirm_close(int i)
{
    Buf *b = B[i];
    if (!buf_dirty(b)) return 1;
    int old = cb;
    cb = i;
    char q[300];
    snprintf(q, sizeof q, "Save changes to %s? (y/n/Esc)", bname(b));
    int a = ask(q, "yn");
    if (!a) { cb = old; return 0; }
    if (a == 'y' && !save_buf(b, 0)) { return 0; }
    cb = old;
    return 1;
}

static void close_buf(int i)
{
    pos_remember(B[i]);
    buf_free(B[i]);
    memmove(B + i, B + i + 1, (nb - i - 1) * sizeof(Buf *));
    nb--;
    if (cb >= nb) cb = nb - 1;
    if (cb > i) cb--;
    if (cb < 0) cb = 0;
}

/* with a session nothing is lost on quit: unsaved files come back on the next start */
static void quit_all(void)
{
    if (!sess_on) for (int i = 0; i < nb; i++) if (!confirm_close(i)) return;
    session_write();
    for (int i = 0; i < nb; i++) pos_remember(B[i]);
    pos_save();
    term_restore();
    exit(0);
}

/* write dirty buffers somewhere safe when the terminal goes away */
static void emergency_save(void)
{
    if (sess_on) {
        session_write();
        for (int i = 0; i < nb; i++) pos_remember(B[i]);
        pos_save();
        term_restore();
        _exit(0);
    }
    for (int i = 0; i < nb; i++) {
        Buf *b = B[i];
        if (!buf_dirty(b)) continue;
        char p[PATH_MAX + 32];
        if (b->path) snprintf(p, sizeof p, "%s.save", b->path);
        else snprintf(p, sizeof p, "%s/zeroeditor-%d-%d.save", getenv("HOME") ? getenv("HOME") : "/tmp", (int)getpid(), i);
        int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) { buf_write_fd(b, fd); close(fd); }
    }
    for (int i = 0; i < nb; i++) pos_remember(B[i]);
    pos_save();
    term_restore();
    _exit(1);
}

/* ---- running commands outside the editor ---- */
static void shquote(Abuf *a, const char *s)
{
    ab_add(a, "'", 1);
    for (; *s; s++) {
        if (*s == '\'') ab_str(a, "'\\''");
        else ab_add(a, s, 1);
    }
    ab_add(a, "'", 1);
}

static void wait_any_key(void)
{
    struct termios t = orig;
    t.c_lflag &= ~(ECHO | ICANON);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSADRAIN, &t);
    char c[16];
    if (read(0, c, sizeof c) < 0) {}
    tcsetattr(0, TCSADRAIN, &orig);
}

static int sudo_save(Buf *b)
{
    char tmp[] = "/tmp/zeroeditor.XXXXXX";
    int fd = mkstemp(tmp);
    if (fd < 0) { set_msg(1, "temp file: %s", strerror(errno)); return 0; }
    int e = buf_write_fd(b, fd);
    close(fd);
    if (e) { unlink(tmp); set_msg(1, "temp file: %s", strerror(e)); return 0; }
    Abuf cmd = { 0 };
    ab_str(&cmd, "sudo tee -- ");
    shquote(&cmd, b->path);
    ab_str(&cmd, " < ");
    shquote(&cmd, tmp);
    ab_str(&cmd, " > /dev/null");
    term_restore();
    printf("\nzedit: saving %s with sudo\n", b->path);
    fflush(stdout);
    int st = system(cmd.s);
    unlink(tmp);
    free(cmd.s);
    int ok = st == 0;
    if (!ok) { printf("sudo failed - press a key"); fflush(stdout); wait_any_key(); }
    term_raw();
    if (ok) {
        struct stat s;
        if (!stat(b->path, &s)) { b->mtime = s.st_mtim; b->have_mtime = 1; }
        buf_mark_saved(b);
        set_msg(0, "Saved with sudo: %s", bname(b));
    } else set_msg(1, "Not saved");
    return ok;
}

static int save_as(Buf *b);

static int save_buf(Buf *b, int force)
{
    if (!b->path) return save_as(b);
    struct stat st;
    if (!force && b->have_mtime && !stat(b->path, &st) &&
        (st.st_mtim.tv_sec != b->mtime.tv_sec || st.st_mtim.tv_nsec != b->mtime.tv_nsec)) {
        if (ask("File changed on disk. Overwrite? (y/n)", "yn") != 'y') { set_msg(0, "Not saved"); return 0; }
    }
    int e = buf_write(b, b->path);
    if (e == EACCES || e == EPERM || e == EROFS) {
        char q[300];
        snprintf(q, sizeof q, "%s: %s. Use sudo? (y/n)", bname(b), e == EROFS ? "read-only" : "no permission");
        if (ask(q, "yn") == 'y') return sudo_save(b);
        set_msg(1, "Not saved");
        return 0;
    }
    if (e) { set_msg(1, "Save failed: %s", strerror(e)); return 0; }
    if (!stat(b->path, &st)) { b->mtime = st.st_mtim; b->have_mtime = 1; }
    buf_mark_saved(b);
    set_msg(0, "Saved %s  %d lines", bname(b), b->n);
    return 1;
}

static int save_as(Buf *b)
{
    char p[PATH_MAX], cwd[PATH_MAX];
    (void)cwd;
    if (b->path) snprintf(p, sizeof p, "%s", b->path);
    else if (panel_shown() && panel_dir()[0]) snprintf(p, sizeof p, "%s/", strcmp(panel_dir(), "/") ? panel_dir() : "");
    else snprintf(p, sizeof p, "%s/", strcmp(start_dir(), "/") ? start_dir() : "");
    if (!prompt("Save as:", p, sizeof p, NULL) || !p[0]) return 0;
    if (p[0] == '~' && p[1] == '/') {
        char t[PATH_MAX];
        snprintf(t, sizeof t, "%s%s", getenv("HOME") ? getenv("HOME") : "", p + 1);
        snprintf(p, sizeof p, "%s", t);
    }
    char *ap = abspath(p);
    struct stat st;
    if (!stat(ap, &st) && S_ISDIR(st.st_mode)) { set_msg(1, "%s is a directory", p); free(ap); return 0; }
    if ((!b->path || strcmp(ap, b->path)) && !stat(ap, &st) && ask("File exists. Overwrite? (y/n)", "yn") != 'y') {
        free(ap);
        return 0;
    }
    free(b->path);
    b->path = ap;
    b->have_mtime = 0;
    int lang = b->lang;
    if (!save_buf(b, 1)) return 0;
    if (!lang) buf_setup(b);
    if (panel_shown()) panel_refresh();
    return 1;
}

static void run_shell(const char *cmd, const char *dir)
{
    session_write();
    term_restore();
    printf("\033[2J\033[H\033[1;33m$ %s\033[0m\n", cmd);
    fflush(stdout);
    char cwd[PATH_MAX];
    int have = getcwd(cwd, sizeof cwd) != NULL;
    if (dir && chdir(dir)) {}
    signal(SIGINT, SIG_DFL);
    int st = system(cmd);
    signal(SIGINT, SIG_IGN);
    if (have && chdir(cwd)) {}
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    printf("\n\033[7m[exit %d] press a key to return\033[0m", code);
    fflush(stdout);
    wait_any_key();
    term_raw();
}

static void expand_cmd(Buf *b, const char *tpl, Abuf *o)
{
    char dir[PATH_MAX] = ".";
    const char *path = b->path ? b->path : "";
    snprintf(dir, sizeof dir, "%s", path);
    char *s = strrchr(dir, '/');
    if (s) { if (s == dir) s[1] = 0; else *s = 0; }
    for (const char *p = tpl; *p; p++) {
        if (*p == '%' && p[1] == 'f') { shquote(o, path); p++; }
        else if (*p == '%' && p[1] == 'd') { shquote(o, dir); p++; }
        else if (*p == '%' && p[1] == 'n') {
            char n[PATH_MAX];
            snprintf(n, sizeof n, "%s", bname(b));
            char *d = strrchr(n, '.');
            if (d && d != n) *d = 0;
            shquote(o, n);
            p++;
        } else ab_add(o, p, 1);
    }
}

/* ---- search ---- */
int s_show, s_ok;
regex_t s_re;
static char s_q[256];
static int s_case, s_regex;

static void s_compile(void)
{
    if (s_ok) regfree(&s_re);
    s_ok = 0;
    if (!s_q[0]) return;
    char pat[1024];
    if (s_regex) snprintf(pat, sizeof pat, "%s", s_q);
    else {
        int o = 0;
        for (const char *p = s_q; *p && o < (int)sizeof pat - 3; p++) {
            if (strchr("\\^$.|?*+()[]{}", *p)) pat[o++] = '\\';
            pat[o++] = *p;
        }
        pat[o] = 0;
    }
    int icase = !s_case;
    if (icase && !s_case) for (const char *p = s_q; *p; p++) if (isupper((unsigned char)*p)) icase = 0;
    s_ok = !regcomp(&s_re, pat, REG_EXTENDED | REG_NEWLINE | (icase ? REG_ICASE : 0));
}

/* first non-empty match starting at or after byte `from` */
int s_match(Line *l, int from, regmatch_t *m)
{
    if (!s_ok) return 0;
    while (from <= l->len) {
        if (regexec(&s_re, l->s + from, 10, m, from ? REG_NOTBOL : 0)) return 0;
        for (int i = 0; i < 10; i++) if (m[i].rm_so >= 0) { m[i].rm_so += from; m[i].rm_eo += from; }
        if (m[0].rm_eo > m[0].rm_so) return 1;
        if (m[0].rm_so >= l->len) return 0;
        from = u8_next(l->s, l->len, m[0].rm_so);
    }
    return 0;
}

static int s_next(Buf *b, int y, int x, int *my, int *mx, int *me, regmatch_t *mm)
{
    regmatch_t m[10];
    for (int i = 0; i <= b->n; i++) {
        int yy = (y + i) % b->n;
        int from = i == 0 ? x : 0;
        if (i == b->n) { if (!x) break; from = 0; }
        if (s_match(&b->ln[yy], from, m) && (i < b->n || m[0].rm_so < x)) {
            *my = yy; *mx = m[0].rm_so; *me = m[0].rm_eo;
            if (mm) memcpy(mm, m, sizeof m);
            return 1;
        }
    }
    return 0;
}

static int s_prev(Buf *b, int y, int x, int *my, int *mx, int *me)
{
    regmatch_t m[10];
    for (int i = 0; i <= b->n; i++) {
        int yy = ((y - i) % b->n + b->n) % b->n;
        int lim = i == 0 ? x : INT_MAX, found = 0, fs = 0, fe = 0;
        Line *l = &b->ln[yy];
        for (int from = 0; s_match(l, from, m) && m[0].rm_so < lim; from = m[0].rm_eo) {
            if (i == b->n && m[0].rm_so < x) continue;
            found = 1; fs = m[0].rm_so; fe = m[0].rm_eo;
        }
        if (found) { *my = yy; *mx = fs; *me = fe; return 1; }
    }
    return 0;
}

static void select_match(Buf *b, int y, int x, int e)
{
    b->sel = 1; b->sy = y; b->sx = x;
    b->cy = y; b->cx = e;
    ensure_visible_centered(b);
}

static int f_oy, f_ox, f_osel, f_osy, f_osx, f_otop, f_otopsub;

static void find_label(void)
{
    static char l[64];
    snprintf(l, sizeof l, "Find%s%s:", s_case ? " [Aa]" : "", s_regex ? " [.*]" : "");
    P.label = l;
}

static void find_go(int dir)
{
    Buf *b = CB;
    int y, x, e;
    int ok;
    if (dir > 0) {
        int sy = b->cy, sx = b->cx;
        if (has_sel(b)) { int y1, x1, y2, x2; sel_range(b, &y1, &x1, &y2, &x2); sy = y1; sx = u8_next(b->ln[y1].s, b->ln[y1].len, x1); if (y1 != y2) { sy = y2; sx = x2; } }
        ok = s_next(b, sy, sx, &y, &x, &e, NULL);
    } else {
        int sy = b->cy, sx = b->cx;
        if (has_sel(b)) { int y1, x1, y2, x2; sel_range(b, &y1, &x1, &y2, &x2); sy = y1; sx = x1; }
        ok = s_prev(b, sy, sx, &y, &x, &e);
    }
    if (ok) select_match(b, y, x, e);
    P.bad = !ok;
    if (!ok) set_msg(1, "Not found: %s", s_q);
}

static int find_cb(int k)
{
    Buf *b = CB;
    if (k == 0) {
        snprintf(s_q, sizeof s_q, "%s", P.buf);
        s_compile();
        s_show = 1;
        int y, x, e;
        if (!s_q[0]) { b->cy = f_oy; b->cx = f_ox; b->sel = 0; P.bad = 0; return 1; }
        if (!s_ok) { P.bad = 1; return 1; }
        if (s_next(b, f_oy, f_ox, &y, &x, &e, NULL)) { select_match(b, y, x, e); P.bad = 0; }
        else { b->cy = f_oy; b->cx = f_ox; b->sel = 0; P.bad = 1; }
        return 1;
    }
    if (k == K_DOWN || k == K_F3 || k == CTRL('n') || k == CTRL('f')) { snprintf(s_q, sizeof s_q, "%s", P.buf); s_compile(); s_show = 1; find_go(1); P.fresh = 0; return 1; }
    if (k == K_UP || k == (KM_SHIFT | K_F3) || k == CTRL('p')) { snprintf(s_q, sizeof s_q, "%s", P.buf); s_compile(); s_show = 1; find_go(-1); P.fresh = 0; return 1; }
    if (k == (KM_ALT | 'c')) { s_case = !s_case; find_label(); P.fresh = 0; find_cb(0); return 1; }
    if (k == (KM_ALT | 'r')) { s_regex = !s_regex; find_label(); P.fresh = 0; find_cb(0); return 1; }
    if (k == K_PASTE || k == CTRL('v')) {
        char t[256];
        int n = prompt_paste(k, t, sizeof t);
        if (P.fresh) { P.len = P.cur = 0; P.buf[0] = 0; P.fresh = 0; }
        if (P.len + n < (int)sizeof P.buf - 1) {
            memmove(P.buf + P.cur + n, P.buf + P.cur, P.len - P.cur + 1);
            memcpy(P.buf + P.cur, t, n);
            P.len += n; P.cur += n;
        }
        find_cb(0);
        return 1;
    }
    return 0;
}

static void prefill_from_sel(Buf *b, char *o, int cap)
{
    if (!has_sel(b)) return;
    int y1, x1, y2, x2;
    sel_range(b, &y1, &x1, &y2, &x2);
    if (y1 != y2 || x2 - x1 >= cap) return;
    memcpy(o, b->ln[y1].s + x1, x2 - x1);
    o[x2 - x1] = 0;
    if (s_regex) s_regex = 0;
}

static void c_find(void)
{
    Buf *b = CB;
    char q[256];
    snprintf(q, sizeof q, "%s", s_q);
    prefill_from_sel(b, q, sizeof q);
    f_oy = b->cy; f_ox = b->cx; f_osel = b->sel; f_osy = b->sy; f_osx = b->sx; f_otop = b->top; f_otopsub = b->topsub;
    if (has_sel(b)) { int y1, x1, y2, x2; sel_range(b, &y1, &x1, &y2, &x2); f_oy = y1; f_ox = x1; }
    find_label();
    if (!prompt(P.label, q, sizeof q, find_cb)) {
        b->cy = f_oy; b->cx = f_ox; b->sel = f_osel; b->sy = f_osy; b->sx = f_osx; b->top = f_otop; b->topsub = f_otopsub;
        if (!f_osel) b->cy = f_oy, b->cx = f_ox;
        s_show = 0;
        msg[0] = 0;
        return;
    }
    snprintf(s_q, sizeof s_q, "%s", q);
    s_compile();
    if (!s_ok) { set_msg(1, "Bad regex"); return; }
    s_show = 1;
    if (!has_sel(b)) find_go(1);
}

static void c_findnext(void) { if (!s_q[0]) { c_find(); return; } s_compile(); s_show = 1; find_go(1); }
static void c_findprev(void) { if (!s_q[0]) { c_find(); return; } s_compile(); s_show = 1; find_go(-1); }

static void expand_repl(Abuf *o, const char *rep, Line *l, regmatch_t *m)
{
    for (const char *p = rep; *p; p++) {
        if (s_regex && *p == '\\' && p[1]) {
            p++;
            if (*p >= '0' && *p <= '9') {
                int g = *p - '0';
                if (m[g].rm_so >= 0) ab_add(o, l->s + m[g].rm_so, m[g].rm_eo - m[g].rm_so);
            } else if (*p == 'n') ab_add(o, "\n", 1);
            else if (*p == 't') ab_add(o, "\t", 1);
            else ab_add(o, p, 1);
        } else ab_add(o, p, 1);
    }
}

static void repl_label(void)
{
    static char l[64];
    snprintf(l, sizeof l, "Replace%s%s:", s_case ? " [Aa]" : "", s_regex ? " [.*]" : "");
    P.label = l;
}

static int repl_cb(int k)
{
    if (k == (KM_ALT | 'c')) { s_case = !s_case; repl_label(); P.fresh = 0; return 1; }
    if (k == (KM_ALT | 'r')) { s_regex = !s_regex; repl_label(); P.fresh = 0; return 1; }
    return 0;
}

static void c_replace(void)
{
    Buf *b = CB;
    char q[256], rep[256] = "";
    snprintf(q, sizeof q, "%s", s_q);
    prefill_from_sel(b, q, sizeof q);
    repl_label();
    if (!prompt(P.label, q, sizeof q, repl_cb) || !q[0]) return;
    snprintf(s_q, sizeof s_q, "%s", q);
    s_compile();
    if (!s_ok) { set_msg(1, "Bad regex"); return; }
    if (!prompt("With:", rep, sizeof rep, NULL)) return;
    s_show = 1;
    buf_begin(b, 0);
    int all = 0, count = 0, y = b->cy, x = b->cx, wrapped = 0, oy = b->cy, ox = b->cx;
    if (has_sel(b)) { int y1, x1, y2, x2; sel_range(b, &y1, &x1, &y2, &x2); y = oy = y1; x = ox = x1; }
    b->sel = 0;
    regmatch_t m[10];
    for (;;) {
        /* search forward from (y,x) without wrapping, then once from the top up to the origin */
        int found = 0, my = 0;
        for (int yy = y; yy < b->n; yy++) {
            if (wrapped && yy > oy) break;
            if (s_match(&b->ln[yy], yy == y ? x : 0, m)) {
                if (wrapped && yy == oy && m[0].rm_so >= ox) break;
                found = 1; my = yy;
                break;
            }
        }
        if (!found) {
            if (wrapped || (oy == 0 && ox == 0)) break;
            wrapped = 1; y = 0; x = 0;
            continue;
        }
        int mx = m[0].rm_so, me = m[0].rm_eo;
        int a = 'y';
        if (!all) {
            select_match(b, my, mx, me);
            a = ask("Replace? (y)es (n)o (a)ll (q)uit", "ynaq");
            b->sel = 0;
            if (!a || a == 'q') break;
            if (a == 'a') all = 1, a = 'y';
        }
        if (a == 'n') { y = my; x = me; continue; }
        Abuf r = { 0 };
        expand_repl(&r, rep, &b->ln[my], m);
        free(buf_delete(b, my, mx, my, me, NULL));
        int ey, ex;
        buf_insert(b, my, mx, r.s ? r.s : "", r.n, &ey, &ex);
        free(r.s);
        if (my == oy && mx < ox) ox += (ex - mx) - (me - mx);
        if (ey != my && my < oy) oy += ey - my;
        b->cy = ey; b->cx = ex;
        y = ey; x = ex;
        count++;
        if (me == mx && x >= b->ln[y].len) { y++; x = 0; if (y >= b->n) break; }
    }
    clampc(b);
    if (count) set_msg(0, "Replaced %d", count);
    else set_msg(1, "Not found: %s", s_q);
}

/* ---- commands ---- */
static int lastcmd, thiscmd;

static void mv_vert(Buf *b, int dir)
{
    Line *l = &b->ln[b->cy];
    if (!b->wrap) {
        if (b->want < 0) b->want = vcol(l, 0, b->cx);
        int ny = b->cy + dir;
        if (ny < 0) { b->cx = 0; return; }
        if (ny >= b->n) { b->cx = l->len; return; }
        b->cy = ny;
        b->cx = byte_at_col(&b->ln[ny], 0, b->ln[ny].len, b->want, 1);
        return;
    }
    int W = text_w(b);
    int cnt = layout(b, b->cy, W), r = cur_row(b->cx, cnt);
    if (b->want < 0) b->want = vcol(l, rs[r], b->cx);
    int ty = b->cy, tr = r + dir;
    if (tr < 0) {
        if (b->cy == 0) { b->cx = 0; return; }
        ty = b->cy - 1;
        cnt = layout(b, ty, W);
        tr = cnt - 1;
    } else if (tr >= cnt) {
        if (b->cy == b->n - 1) { b->cx = l->len; return; }
        ty = b->cy + 1;
        cnt = layout(b, ty, W);
        tr = 0;
    }
    Line *t = &b->ln[ty];
    int from = rs[tr], to = tr + 1 < cnt ? rs[tr + 1] : t->len;
    b->cy = ty;
    b->cx = byte_at_col(t, from, to, b->want, tr == cnt - 1);
}

static void mv_left(Buf *b)
{
    if (b->cx > 0) b->cx = u8_prev(b->ln[b->cy].s, b->cx);
    else if (b->cy > 0) { b->cy--; b->cx = b->ln[b->cy].len; }
}

static void mv_right(Buf *b)
{
    Line *l = &b->ln[b->cy];
    if (b->cx < l->len) b->cx = u8_next(l->s, l->len, b->cx);
    else if (b->cy < b->n - 1) { b->cy++; b->cx = 0; }
}

static void mv_word(Buf *b, int dir)
{
    if (dir < 0) {
        if (b->cx == 0) { mv_left(b); return; }
        Line *l = &b->ln[b->cy];
        int x = b->cx;
        while (x > 0 && !isword((unsigned char)l->s[x - 1])) x--;
        while (x > 0 && isword((unsigned char)l->s[x - 1])) x--;
        b->cx = x;
    } else {
        Line *l = &b->ln[b->cy];
        if (b->cx == l->len) { mv_right(b); return; }
        int x = b->cx;
        while (x < l->len && !isword((unsigned char)l->s[x])) x++;
        while (x < l->len && isword((unsigned char)l->s[x])) x++;
        b->cx = x;
    }
}

static void mv_home(Buf *b)
{
    int ind = indent_of(&b->ln[b->cy]);
    b->cx = b->cx == ind ? 0 : ind;
}

static void page(Buf *b, int dir)
{
    int H = text_h(), row = cursor_screen_row(b);
    if (row < 0 || row >= H) row = H / 2;
    for (int i = 0; i < H - 1; i++) mv_vert(b, dir);
    set_top_row(b, row);
}

static void type_text(Buf *b, const char *s, int n)
{
    if (has_sel(b)) del_sel(b);
    b->sel = 0;
    ins(b, s, n);
}

static void type_char(Buf *b, int c)
{
    char t[4];
    int n = u8_enc(c, t);
    /* undo per word: a space stays with the word before it */
    if (c == ' ') { buf_begin(b, b->lastkind == 2 ? 2 : 1); b->lastkind = 2; }
    else buf_begin(b, 1);
    if (has_sel(b)) { buf_begin(b, 0); del_sel(b); }
    b->sel = 0;
    /* closing brace on a blank line: drop one indent level */
    Line *l = &b->ln[b->cy];
    if ((c == '}' || c == ']' || c == ')') && langs[b->lang].lc && b->cx == l->len && indent_of(l) == l->len && l->len) {
        int x = l->len, k = 0;
        if (l->s[x - 1] == '\t') k = 1;
        else while (k < b->iw && x - k > 0 && l->s[x - k - 1] == ' ') k++;
        free(buf_delete(b, b->cy, x - k, b->cy, x, NULL));
        b->cx = x - k;
    }
    ins(b, t, n);
}

static void c_enter(Buf *b)
{
    buf_begin(b, 0);
    if (has_sel(b)) del_sel(b);
    b->sel = 0;
    Line *l = &b->ln[b->cy];
    if (!cfg.autoindent) { ins(b, "\n", 1); return; }
    /* blank line made only of indentation: clear it */
    if (b->cx == l->len && l->len && indent_of(l) == l->len) {
        free(buf_delete(b, b->cy, 0, b->cy, l->len, NULL));
        b->cx = 0;
        ins(b, "\n", 1);
        return;
    }
    int ind = indent_of(l);
    if (ind > b->cx) ind = b->cx;
    char t[600];
    int n = 0;
    t[n++] = '\n';
    if (ind > 500) ind = 500;
    memcpy(t + n, l->s, ind);
    n += ind;
    int p = b->cx;
    while (p > 0 && l->s[p - 1] == ' ') p--;
    char before = p > 0 ? l->s[p - 1] : 0, after = b->cx < l->len ? l->s[b->cx] : 0;
    int opener = before && strchr("{[(", before) && langs[b->lang].mode != M_MD && b->lang != 0;
    if (before == ':' && !strcmp(langs[b->lang].name, "Python")) opener = 1;
    /* remove spaces left at the end of the line we are splitting */
    if (p < b->cx) { free(buf_delete(b, b->cy, p, b->cy, b->cx, NULL)); b->cx = p; }
    if (opener) {
        char u[17];
        indent_unit(b, u, vcol(l, 0, ind));
        memcpy(t + n, u, strlen(u));
        n += strlen(u);
        if ((before == '{' && after == '}') || (before == '[' && after == ']') || (before == '(' && after == ')')) {
            ins(b, t, n);
            int cy = b->cy, cx = b->cx;
            char t2[520];
            t2[0] = '\n';
            memcpy(t2 + 1, b->ln[cy - 1].s, ind);
            ins(b, t2, ind + 1);
            b->cy = cy; b->cx = cx;
            return;
        }
    }
    ins(b, t, n);
    /* skip leading blanks of the moved text */
    Line *nl = &b->ln[b->cy];
    int k = b->cx;
    while (k < nl->len && (nl->s[k] == ' ' || nl->s[k] == '\t')) k++;
    if (k > b->cx) free(buf_delete(b, b->cy, b->cx, b->cy, k, NULL));
}

static void c_backspace(Buf *b)
{
    buf_begin(b, 3);
    if (has_sel(b)) { buf_begin(b, 0); del_sel(b); return; }
    b->sel = 0;
    if (b->cx == 0) {
        if (b->cy == 0) return;
        int px = b->ln[b->cy - 1].len;
        free(buf_delete(b, b->cy - 1, px, b->cy, 0, NULL));
        b->cy--; b->cx = px;
        return;
    }
    Line *l = &b->ln[b->cx ? b->cy : b->cy];
    int x = u8_prev(l->s, b->cx);
    if (b->expand && indent_of(l) >= b->cx && l->s[b->cx - 1] == ' ') {
        int col = vcol(l, 0, b->cx), target = (col - 1) / b->iw * b->iw;
        x = b->cx;
        while (x > 0 && l->s[x - 1] == ' ' && vcol(l, 0, x) > target) x--;
    }
    free(buf_delete(b, b->cy, x, b->cy, b->cx, NULL));
    b->cx = x;
}

static void c_delete(Buf *b)
{
    buf_begin(b, 4);
    if (has_sel(b)) { buf_begin(b, 0); del_sel(b); return; }
    b->sel = 0;
    Line *l = &b->ln[b->cy];
    if (b->cx >= l->len) {
        if (b->cy >= b->n - 1) return;
        free(buf_delete(b, b->cy, l->len, b->cy + 1, 0, NULL));
        return;
    }
    free(buf_delete(b, b->cy, b->cx, b->cy, u8_next(l->s, l->len, b->cx), NULL));
}

static void c_delword(Buf *b, int dir)
{
    buf_begin(b, 0);
    if (has_sel(b)) { del_sel(b); return; }
    b->sel = 0;
    int y = b->cy, x = b->cx;
    mv_word(b, dir);
    if (dir < 0) free(buf_delete(b, b->cy, b->cx, y, x, NULL));
    else { free(buf_delete(b, y, x, b->cy, b->cx, NULL)); b->cy = y; b->cx = x; }
}

static void indent_lines(Buf *b, int dir)
{
    int y1, y2;
    sel_lines(b, &y1, &y2);
    buf_begin(b, 0);
    for (int y = y1; y <= y2; y++) {
        Line *l = &b->ln[y];
        if (dir > 0) {
            if (!l->len) continue;
            char u[17];
            indent_unit(b, u, 0);
            int n = strlen(u);
            buf_insert(b, y, 0, u, n, NULL, NULL);
            if (b->cy == y && b->cx > 0) b->cx += n;
            if (b->sel && b->sy == y && b->sx > 0) b->sx += n;
        } else {
            int k = 0;
            if (l->len && l->s[0] == '\t') k = 1;
            else while (k < b->iw && k < l->len && l->s[k] == ' ') k++;
            if (!k) continue;
            free(buf_delete(b, y, 0, y, k, NULL));
            if (b->cy == y) b->cx = b->cx > k ? b->cx - k : 0;
            if (b->sel && b->sy == y) b->sx = b->sx > k ? b->sx - k : 0;
        }
    }
}

static void c_tab(Buf *b)
{
    if (has_sel(b)) {
        int y1, x1, y2, x2;
        sel_range(b, &y1, &x1, &y2, &x2);
        if (y1 != y2) { indent_lines(b, 1); return; }
    }
    buf_begin(b, 0);
    if (has_sel(b)) del_sel(b);
    b->sel = 0;
    char u[17];
    indent_unit(b, u, vcol(&b->ln[b->cy], 0, b->cx));
    ins(b, u, strlen(u));
}

static void c_copy_impl(Buf *b, int cut)
{
    if (has_sel(b)) {
        int y1, x1, y2, x2, n;
        sel_range(b, &y1, &x1, &y2, &x2);
        char *t = buf_text(b, y1, x1, y2, x2, &n);
        clip_set(t, n, 0);
        free(t);
        if (cut) { buf_begin(b, 0); del_sel(b); }
        else b->sel = 0;
        set_msg(0, "%s %d bytes", cut ? "Cut" : "Copied", n);
        return;
    }
    /* no selection: whole line */
    Line *l = &b->ln[b->cy];
    char *t = xrealloc(NULL, l->len + 2);
    memcpy(t, l->s, l->len);
    t[l->len] = '\n';
    if (cut && lastcmd == 'k' && clip) {        /* consecutive cuts collect lines */
        char *u = xrealloc(NULL, cliplen + l->len + 1);
        memcpy(u, clip, cliplen);
        memcpy(u + cliplen, t, l->len + 1);
        clip_set(u, cliplen + l->len + 1, 1);
        free(u);
    } else clip_set(t, l->len + 1, 1);
    free(t);
    if (cut) {
        buf_begin(b, lastcmd == 'k' ? 5 : 0);
        b->lastkind = 5;
        if (b->cy < b->n - 1) free(buf_delete(b, b->cy, 0, b->cy + 1, 0, NULL));
        else if (b->cy > 0) { free(buf_delete(b, b->cy - 1, b->ln[b->cy - 1].len, b->cy, l->len, NULL)); b->cy--; }
        else free(buf_delete(b, 0, 0, 0, l->len, NULL));
        b->cx = 0;
        clampc(b);
        thiscmd = 'k';
        set_msg(0, "Cut line");
    } else set_msg(0, "Copied line");
}

static void c_paste_text(Buf *b, const char *s, int n, int line)
{
    buf_begin(b, 0);
    if (has_sel(b)) del_sel(b);
    b->sel = 0;
    if (line && n && s[n - 1] == '\n') {
        int x = b->cx;
        int ey, ex;
        buf_insert(b, b->cy, 0, s, n, &ey, &ex);
        b->cy = ey;
        b->cx = x;
        clampc(b);
        return;
    }
    ins(b, s, n);
}

static void c_paste(Buf *b)
{
    int n, line;
    char *s = clip_get(&n, &line);
    if (!n) { set_msg(0, "Clipboard is empty"); free(s); return; }
    /* CRLF from other systems */
    int o = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] == '\r') { s[o++] = '\n'; if (i + 1 < n && s[i + 1] == '\n') i++; }
        else s[o++] = s[i];
    }
    c_paste_text(b, s, o, line);
    free(s);
}

static void c_dup(Buf *b)
{
    buf_begin(b, 0);
    if (has_sel(b)) {
        int y1, x1, y2, x2, n;
        sel_range(b, &y1, &x1, &y2, &x2);
        char *t = buf_text(b, y1, x1, y2, x2, &n);
        int ey, ex;
        buf_insert(b, y2, x2, t, n, &ey, &ex);
        free(t);
        b->sel = 1; b->sy = y2; b->sx = x2; b->cy = ey; b->cx = ex;
        return;
    }
    Line *l = &b->ln[b->cy];
    char *t = xrealloc(NULL, l->len + 2);
    t[0] = '\n';
    memcpy(t + 1, l->s, l->len);
    buf_insert(b, b->cy, l->len, t, l->len + 1, NULL, NULL);
    free(t);
    b->cy++;
}

static void c_moveline(Buf *b, int dir)
{
    int y1, y2;
    sel_lines(b, &y1, &y2);
    if ((dir < 0 && y1 == 0) || (dir > 0 && y2 >= b->n - 1)) return;
    buf_begin(b, 6);
    int n;
    if (dir < 0) {
        char *prev = buf_text(b, y1 - 1, 0, y1 - 1, b->ln[y1 - 1].len, &n);
        free(buf_delete(b, y1 - 1, 0, y1, 0, NULL));
        char *t = xrealloc(NULL, n + 2);
        t[0] = '\n';
        memcpy(t + 1, prev, n);
        buf_insert(b, y2 - 1, b->ln[y2 - 1].len, t, n + 1, NULL, NULL);
        free(prev); free(t);
    } else {
        char *next = buf_text(b, y2 + 1, 0, y2 + 1, b->ln[y2 + 1].len, &n);
        free(buf_delete(b, y2, b->ln[y2].len, y2 + 1, b->ln[y2 + 1].len, NULL));
        char *t = xrealloc(NULL, n + 2);
        memcpy(t, next, n);
        t[n] = '\n';
        buf_insert(b, y1, 0, t, n + 1, NULL, NULL);
        free(next); free(t);
    }
    b->cy += dir;
    if (b->sel) b->sy += dir;
    clampc(b);
}

static void c_comment(Buf *b)
{
    const Lang *L = &langs[b->lang];
    const char *lc = L->lc, *bs = L->bs, *be = L->be;
    if (!lc && !bs) { lc = "#"; }
    if (L->mode == M_MD || L->mode == M_HTML || (!lc && bs)) lc = NULL;
    if (!lc && !bs) return;
    int y1, y2;
    sel_lines(b, &y1, &y2);
    buf_begin(b, 0);
    int all = 1, minind = INT_MAX;
    for (int y = y1; y <= y2; y++) {
        Line *l = &b->ln[y];
        int i = indent_of(l);
        if (i == l->len) continue;
        if (i < minind) minind = i;
        if (lc ? strncmp(l->s + i, lc, strlen(lc)) : strncmp(l->s + i, bs, strlen(bs))) all = 0;
    }
    if (minind == INT_MAX) return;
    for (int y = y1; y <= y2; y++) {
        Line *l = &b->ln[y];
        int i = indent_of(l);
        if (i == l->len) continue;
        int d = 0;
        if (all) {
            if (lc) {
                int k = strlen(lc);
                if (l->s[i + k] == ' ') k++;
                free(buf_delete(b, y, i, y, i + k, NULL));
                d = -k;
            } else {
                int k = strlen(bs);
                if (l->s[i + k] == ' ') k++;
                free(buf_delete(b, y, i, y, i + k, NULL));
                l = &b->ln[y];
                int e = strlen(be), end = l->len;
                if (end >= e && !strncmp(l->s + end - e, be, e)) {
                    int s = end - e;
                    if (s > 0 && l->s[s - 1] == ' ') s--;
                    free(buf_delete(b, y, s, y, end, NULL));
                }
                d = -k;
            }
            if (b->cy == y) b->cx = b->cx + d < i ? i : b->cx + d;
            if (b->sel && b->sy == y) b->sx = b->sx + d < i ? i : b->sx + d;
        } else {
            char t[16];
            snprintf(t, sizeof t, "%s ", lc ? lc : bs);
            int k = strlen(t);
            buf_insert(b, y, minind, t, k, NULL, NULL);
            if (!lc) {
                char e[16];
                snprintf(e, sizeof e, " %s", be);
                buf_insert(b, y, b->ln[y].len, e, strlen(e), NULL, NULL);
            }
            if (b->cy == y && b->cx >= minind) b->cx += k;
            if (b->sel && b->sy == y && b->sx >= minind) b->sx += k;
        }
    }
    clampc(b);
}

static void c_selline(Buf *b)
{
    if (!has_sel(b)) { b->sel = 1; b->sy = b->cy; b->sx = 0; }
    else if (b->sx != 0 || b->sy > b->cy) { int y1, x1, y2, x2; sel_range(b, &y1, &x1, &y2, &x2); b->sy = y1; b->sx = 0; b->cy = y2; b->cx = x2; }
    if (b->cy < b->n - 1) { b->cy++; b->cx = 0; }
    else b->cx = b->ln[b->cy].len;
}

static void c_case(Buf *b, int up)
{
    if (!has_sel(b)) { set_msg(0, "Select some text first"); return; }
    int y1, x1, y2, x2, n;
    sel_range(b, &y1, &x1, &y2, &x2);
    char *t = buf_text(b, y1, x1, y2, x2, &n);
    Abuf o = { 0 };
    for (int i = 0; i < n;) {
        uint32_t cp;
        int k = u8_dec(t + i, n - i, &cp);
        if (cp == 0xFFFFFFFF) { ab_add(&o, t + i, 1); i++; continue; }
        cp = up ? towupper(cp) : towlower(cp);
        char e[4];
        ab_add(&o, e, u8_enc(cp, e));
        i += k;
    }
    buf_begin(b, 0);
    free(buf_delete(b, y1, x1, y2, x2, NULL));
    int ey, ex;
    buf_insert(b, y1, x1, o.s ? o.s : "", o.n, &ey, &ex);
    b->sel = 1; b->sy = y1; b->sx = x1; b->cy = ey; b->cx = ex;
    free(t); free(o.s);
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void c_sort(Buf *b)
{
    int y1 = 0, y2 = b->n - 1;
    if (has_sel(b)) sel_lines(b, &y1, &y2);
    if (y2 <= y1) return;
    int cnt = y2 - y1 + 1, n;
    char **v = xrealloc(NULL, cnt * sizeof(char *));
    for (int i = 0; i < cnt; i++) v[i] = b->ln[y1 + i].s;
    qsort(v, cnt, sizeof(char *), cmp_str);
    Abuf o = { 0 };
    for (int i = 0; i < cnt; i++) { ab_str(&o, v[i]); if (i < cnt - 1) ab_add(&o, "\n", 1); }
    free(v);
    char *old = buf_text(b, y1, 0, y2, b->ln[y2].len, &n);
    if (n == o.n && !memcmp(old, o.s, n)) { free(old); free(o.s); set_msg(0, "Already sorted"); return; }
    free(old);
    buf_begin(b, 0);
    free(buf_delete(b, y1, 0, y2, b->ln[y2].len, NULL));
    buf_insert(b, y1, 0, o.s, o.n, NULL, NULL);
    free(o.s);
    b->sel = 0;
    clampc(b);
    set_msg(0, "Sorted %d lines", cnt);
}

static void c_trim(Buf *b)
{
    buf_begin(b, 0);
    int cnt = 0;
    for (int y = 0; y < b->n; y++) {
        Line *l = &b->ln[y];
        int e = l->len;
        while (e > 0 && (l->s[e - 1] == ' ' || l->s[e - 1] == '\t')) e--;
        if (e < l->len) { free(buf_delete(b, y, e, y, l->len, NULL)); cnt++; }
    }
    clampc(b);
    set_msg(0, "Trimmed %d lines", cnt);
}

static void c_goto(Buf *b)
{
    char t[64] = "";
    if (!prompt("Go to line[:col]:", t, sizeof t, NULL) || !t[0]) return;
    int line = 0, col = 0;
    if (t[0] == '+' || t[0] == '-') line = b->cy + 1 + atoi(t);
    else sscanf(t, "%d:%d", &line, &col);
    if (line < 0) line = b->n + line + 1;
    if (line < 1) line = 1;
    b->sel = 0;
    b->cy = line - 1;
    b->cx = 0;
    clampc(b);
    if (col > 0) b->cx = byte_at_col(&b->ln[b->cy], 0, b->ln[b->cy].len, col - 1, 1);
    center(b);
}

static void c_run(Buf *b, int ask_cmd)
{
    const char *def = langs[b->lang].run;
    if (b->path) {
        char dir[PATH_MAX];
        snprintf(dir, sizeof dir, "%s", b->path);
        char *s = strrchr(dir, '/');
        if (s) *s = 0;
        char mk[PATH_MAX + 16];
        snprintf(mk, sizeof mk, "%s/Makefile", dir);
        if ((b->lang == 1 || b->lang == 2) && !access(mk, R_OK)) def = "make";
    }
    if (ask_cmd || (!b->run[0] && !def)) {
        char t[256];
        snprintf(t, sizeof t, "%s", b->run[0] ? b->run : def ? def : "");
        if (!prompt("Run command (%f file, %d dir):", t, sizeof t, NULL)) return;
        snprintf(b->run, sizeof b->run, "%s", t);
        if (!t[0]) return;
    }
    if (!b->path) { if (!save_as(b)) return; }
    else if (buf_dirty(b) && !save_buf(b, 0)) return;
    Abuf cmd = { 0 };
    expand_cmd(b, b->run[0] ? b->run : def, &cmd);
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", b->path);
    char *s = strrchr(dir, '/');
    if (s) { if (s == dir) s[1] = 0; else *s = 0; }
    run_shell(cmd.s, dir);
    free(cmd.s);
}

/* run a shell command; with a selection, pipe it through the command */
static void c_shell(Buf *b)
{
    static char last[256];
    char t[256];
    snprintf(t, sizeof t, "%s", last);
    int sel = has_sel(b);
    if (!prompt(sel ? "Filter selection through:" : "Insert output of:", t, sizeof t, NULL) || !t[0]) return;
    snprintf(last, sizeof last, "%s", t);
    char in[] = "/tmp/ze-in.XXXXXX", outp[] = "/tmp/ze-out.XXXXXX", errp[] = "/tmp/ze-err.XXXXXX";
    int fi = mkstemp(in), fo = mkstemp(outp), fe = mkstemp(errp);
    if (fi < 0 || fo < 0 || fe < 0) { set_msg(1, "temp files: %s", strerror(errno)); return; }
    int y1 = b->cy, x1 = b->cx, y2 = b->cy, x2 = b->cx, n;
    if (sel) {
        sel_range(b, &y1, &x1, &y2, &x2);
        char *s = buf_text(b, y1, x1, y2, x2, &n);
        if (write(fi, s, n) < 0) {}
        free(s);
    }
    close(fi); close(fo); close(fe);
    Abuf cmd = { 0 };
    ab_str(&cmd, "( ");
    ab_str(&cmd, t);
    ab_str(&cmd, " ) < ");
    shquote(&cmd, in);
    ab_str(&cmd, " > ");
    shquote(&cmd, outp);
    ab_str(&cmd, " 2> ");
    shquote(&cmd, errp);
    set_msg(0, "Running: %s", t);
    draw();
    int st = system(cmd.s);
    free(cmd.s);
    Abuf o = { 0 }, e = { 0 };
    char tb[4096];
    FILE *f;
    if ((f = fopen(outp, "r"))) { size_t k; while ((k = fread(tb, 1, sizeof tb, f)) > 0) ab_add(&o, tb, k); fclose(f); }
    if ((f = fopen(errp, "r"))) { size_t k; while ((k = fread(tb, 1, sizeof tb, f)) > 0) ab_add(&e, tb, k); fclose(f); }
    unlink(in); unlink(outp); unlink(errp);
    if (st != 0) {
        char *nl = e.s ? strchr(e.s, '\n') : NULL;
        if (nl) *nl = 0;
        set_msg(1, "exit %d: %s", WIFEXITED(st) ? WEXITSTATUS(st) : -1, e.s ? e.s : "");
    } else {
        if (sel && o.n && o.s[o.n - 1] == '\n' && !(x2 == 0 && y2 > y1)) o.n--;   /* keep the shape of the selection */
        buf_begin(b, 0);
        if (sel) { free(buf_delete(b, y1, x1, y2, x2, NULL)); b->cy = y1; b->cx = x1; }
        int ey, ex;
        buf_insert(b, b->cy, b->cx, o.s ? o.s : "", o.n, &ey, &ex);
        b->sel = sel ? 1 : 0;
        b->sy = y1; b->sx = x1;
        b->cy = ey; b->cx = ex;
        set_msg(0, "%d bytes", o.n);
    }
    free(o.s); free(e.s);
}

static void c_open(void)
{
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", start_dir());
    if (CB->path) {
        snprintf(dir, sizeof dir, "%s", CB->path);
        char *s = strrchr(dir, '/');
        if (s) { if (s == dir) s[1] = 0; else *s = 0; }
    }
    char *p = browse(dir);
    if (p) { open_file(p, 0, 0); free(p); }
}

static void c_buflist(void)
{
    Item *it = xrealloc(NULL, nb * sizeof(Item));
    char (*h)[8] = xrealloc(NULL, nb * 8);
    for (int i = 0; i < nb; i++) {
        it[i].text = xstrdup(B[i]->path ? B[i]->path : "untitled");
        snprintf(h[i], 8, "%s", buf_dirty(B[i]) ? "*" : "");
        it[i].hint = h[i];
    }
    char f[128] = "";
    int r = pick("Switch file:", it, nb, cb, f, 0, "Enter switch  type to filter  Esc");
    if (r >= 0) cb = r;
    for (int i = 0; i < nb; i++) free(it[i].text);
    free(it); free(h);
}

static void c_syntax(Buf *b)
{
    Item it[64];
    for (int i = 0; i < nlangs; i++) it[i] = (Item){ (char *)langs[i].name, NULL, 0 };
    char f[128] = "";
    int r = pick("Syntax:", it, nlangs, b->lang, f, 0, "Enter choose  Esc");
    if (r >= 0) { b->lang = r; b->stvalid = 0; }
}

static const char *keyhelp[] = {
    "CardputerZero keys (in zeroterm)",
    "",
    "Fn+F / X / Z / C   Up / Down / Left / Right",
    "Fn+K / N           Home / End",
    "Fn+L / M           Page Up / Page Down",
    "Fn+Backspace       Delete",
    "Fn+1..0            F1..F10",
    "",
    "Ctrl, Alt, Shift are sticky in zeroterm:",
    "tap once = next key, tap twice = lock.",
    "Ctrl+Space or Alt+M starts a selection;",
    "then move with the arrows (Fn+F/X/Z/C).",
    "Shift+Left/Right also select.",
    "",
    "zeroterm keeps Alt+Q S U F O V T N P Z K 1 2",
    "for itself, so the editor uses Ctrl keys.",
    "Alt+Z / Alt+K: Vietnamese input (vnimed).",
    "Ctrl+1 / Ctrl+2: smaller / bigger text",
    "(menus stay small). Alt+1 / Alt+2 are",
    "zeroterm's: they size the whole terminal.",
    "",
    "Find prompt: Up/Down prev/next match,",
    "Alt+C case sensitive, Alt+R regex.",
    "",
    "Unsaved work is autosaved: Ctrl+Q keeps",
    "all tabs and edits for the next start.",
    "",
    "F10 (Fn+0) or Alt+E: menu bar. Left/Right",
    "menus, Enter runs, Esc closes.",
    "Ctrl+B: files panel. In the panel: Enter",
    "open, Left/Bksp up, type to jump, Ctrl+N",
    "new file here, Alt+D dotfiles, Esc/Tab",
    "back to the text.",
    "F4: Markdown preview (Esc to edit).",
    "",
    "Tabs (row 2): Alt+H / Alt+J previous/next",
    "(2 keys: , . and arrows need Sym/Fn here).",
    "Alt+Shift+H / J move the tab left / right;",
    "move the tab; Ctrl+E list; F10 then T",
    "lists every tab. <2 / 3> = tabs hidden.",
    "Tabs not on screen are packed to save RAM.",
    "",
    "Settings: ~/.config/zeroeditor/config",
};

static void c_keyhelp(void);

static void c_tabwidth(void)
{
    char t[16];
    snprintf(t, sizeof t, "%d", CB->expand ? CB->iw : cfg.tabw);
    if (!prompt(CB->expand ? "Indent width:" : "Tab width:", t, sizeof t, NULL)) return;
    int n = atoi(t);
    if (n < 1 || n > 16) { set_msg(1, "1..16"); return; }
    if (CB->expand) CB->iw = n;
    else { cfg.tabw = n; CB->iw = n; cfg_save(); }
    scr_invalidate();
}

static void c_info(Buf *b)
{
    long bytes = 0, words = 0;
    for (int y = 0; y < b->n; y++) {
        Line *l = &b->ln[y];
        bytes += l->len + 1;
        for (int i = 0; i < l->len; i++)
            if (!isspace((unsigned char)l->s[i]) && (i == 0 || isspace((unsigned char)l->s[i - 1]))) words++;
    }
    set_msg(0, "%d lines, %ld words, %ld bytes, %s, %s %d", b->n, words, bytes, b->crlf ? "CRLF" : "LF",
            b->expand ? "spaces" : "tabs", b->expand ? b->iw : cfg.tabw);
}

static void c_reload(Buf *b)
{
    if (!b->path) return;
    if (buf_dirty(b) && ask("Discard changes and reload? (y/n)", "yn") != 'y') return;
    int cy = b->cy, cx = b->cx;
    Buf *n = buf_new();
    if (buf_load(n, b->path) < 0) { set_msg(1, "%s", strerror(errno)); buf_free(n); return; }
    n->path = b->path;
    b->path = NULL;
    n->lang = b->lang; n->iw = b->iw; n->expand = b->expand; n->wrap = b->wrap;
    memcpy(n->run, b->run, sizeof n->run);
    n->cy = cy; n->cx = cx;
    clampc(n);
    buf_free(b);
    B[cb] = n;
    center(n);
    set_msg(0, "Reloaded");
}

/* ---- command table (also the Ctrl+P palette and help) ---- */
enum {
    C_SAVE = 1, C_SAVEAS, C_SAVEALL, C_OPEN, C_NEW, C_CLOSE, C_QUIT, C_BUFS, C_NEXTB, C_PREVB, C_RELOAD,
    C_UNDO, C_REDO, C_COPY, C_CUT, C_PASTE, C_SELALL, C_SELLINE, C_MARK, C_CUTLINE, C_DUP, C_LUP, C_LDOWN,
    C_COMMENT, C_INDENT, C_DEDENT, C_DWL, C_DWR, C_FIND, C_FNEXT, C_FPREV, C_REPL, C_GOTO, C_BRACKET,
    C_RUN, C_SETRUN, C_SHELL, C_NUMS, C_WRAP, C_SYNTAX, C_TABW, C_INDMODE, C_CRLF, C_TRIM, C_SORT,
    C_UPPER, C_LOWER, C_DATE, C_INFO, C_KEYS, C_AUTOIND, C_MENU, C_PALETTE, C_PANEL, C_MDVIEW, C_TOPBAR, C_NEWTAB, C_CLOSEOTH, C_TABL, C_TABR, C_FONTUP, C_FONTDN,
};

static const struct { int id; const char *name, *keys; } cmds[] = {
    { C_KEYS, "Help: keys and all commands", "F1" },
    { C_MENU, "Menu bar", "F10" },
    { C_PALETTE, "Command palette...", "Ctrl+P" },
    { C_PANEL, "Files panel (show/focus/hide)", "Ctrl+B" },
    { C_MDVIEW, "Markdown preview", "F4" },
    { C_TOPBAR, "Show/hide menu + tabs rows", "" },
    { C_SAVE, "Save", "Ctrl+S" },
    { C_SAVEAS, "Save as...", "Alt+A" },
    { C_OPEN, "Open file...", "Ctrl+O" },
    { C_NEW, "New file", "Ctrl+N" },
    { C_CLOSE, "Close tab", "Ctrl+W" },
    { C_QUIT, "Quit", "Ctrl+Q" },
    { C_NEWTAB, "New tab", "Ctrl+N" },
    { C_BUFS, "Switch tab (list)...", "Ctrl+E" },
    { C_NEXTB, "Next tab", "Alt+J" },
    { C_PREVB, "Previous tab", "Alt+H" },
    { C_TABL, "Move tab left", "Alt+Shift+H" },
    { C_TABR, "Move tab right", "Alt+Shift+J" },
    { C_CLOSEOTH, "Close other tabs", "" },
    { C_SAVEALL, "Save all", "" },
    { C_RELOAD, "Reload from disk", "" },
    { C_UNDO, "Undo", "Ctrl+Z" },
    { C_REDO, "Redo", "Ctrl+Y" },
    { C_COPY, "Copy (line if no selection)", "Ctrl+C" },
    { C_CUT, "Cut (line if no selection)", "Ctrl+X" },
    { C_PASTE, "Paste", "Ctrl+V" },
    { C_SELALL, "Select all", "Ctrl+A" },
    { C_SELLINE, "Select line", "Ctrl+L" },
    { C_MARK, "Start/stop selection (mark)", "Ctrl+Space" },
    { C_CUTLINE, "Cut line", "Ctrl+K" },
    { C_DUP, "Duplicate line/selection", "Ctrl+D" },
    { C_LUP, "Move line up", "Ctrl+Up" },
    { C_LDOWN, "Move line down", "Ctrl+Down" },
    { C_COMMENT, "Toggle comment", "Alt+/" },
    { C_INDENT, "Indent", "Tab" },
    { C_DEDENT, "Unindent", "Shift+Tab" },
    { C_DWL, "Delete word left", "Alt+Bksp" },
    { C_DWR, "Delete word right", "Alt+D" },
    { C_FIND, "Find", "Ctrl+F" },
    { C_FNEXT, "Find next", "F3" },
    { C_FPREV, "Find previous", "Shift+F3" },
    { C_REPL, "Replace", "Ctrl+R" },
    { C_GOTO, "Go to line", "Ctrl+G" },
    { C_BRACKET, "Go to matching bracket", "Ctrl+]" },
    { C_RUN, "Run file", "F5" },
    { C_SETRUN, "Set run command...", "Shift+F5" },
    { C_SHELL, "Shell command / filter selection", "Alt+X" },
    { C_FONTUP, "Bigger text", "Ctrl+2" },
    { C_FONTDN, "Smaller text", "Ctrl+1" },
    { C_NUMS, "Toggle line numbers", "Alt+L" },
    { C_WRAP, "Toggle soft wrap", "Alt+W" },
    { C_AUTOIND, "Toggle auto-indent", "" },
    { C_SYNTAX, "Syntax...", "" },
    { C_TABW, "Tab / indent width...", "" },
    { C_INDMODE, "Indent with tabs/spaces", "" },
    { C_CRLF, "Line endings LF/CRLF", "" },
    { C_TRIM, "Trim trailing spaces", "" },
    { C_SORT, "Sort lines", "" },
    { C_UPPER, "UPPERCASE selection", "" },
    { C_LOWER, "lowercase selection", "" },
    { C_DATE, "Insert date and time", "" },
    { C_INFO, "File info", "" },
};
#define NCMDS (int)(sizeof cmds / sizeof cmds[0])

static int cmd_at(int id)
{
    for (int i = 0; i < NCMDS; i++) if (cmds[i].id == id) return i;
    return 0;
}

static void c_keyhelp(void)
{
    int nk = sizeof keyhelp / sizeof keyhelp[0], n = 0;
    Item *it = xrealloc(NULL, (nk + NCMDS + 20) * sizeof(Item));
    static const char *menuhelp[] = {
        "MENU BAR (top row)",
        "Open it: Fn+0 (F10) or Alt+E.",
        "Then: Fn+Z / Fn+C  previous / next menu",
        "      Fn+F / Fn+X  up / down",
        "      Enter run, Esc close.",
        "      Orange letter = jump to that menu",
        "      (F File, E Edit, I Find, T Tabs,",
        "       V View, R Run).",
        "No mouse or touch on CardputerZero.",
        "",
    };
    for (unsigned i = 0; i < sizeof menuhelp / sizeof menuhelp[0]; i++) it[n++] = (Item){ (char *)menuhelp[i], NULL, 0 };
    it[n++] = (Item){ "All commands (also in F10 menu, Ctrl+P):", NULL, 0 };
    for (int i = 0; i < NCMDS; i++) it[n++] = (Item){ (char *)cmds[i].name, cmds[i].keys, 0 };
    it[n++] = (Item){ "", NULL, 0 };
    for (int i = 0; i < nk; i++) it[n++] = (Item){ (char *)keyhelp[i], NULL, 0 };
    char f[4] = "";
    pick("zedit " ZE_VERSION " help", it, n, 0, f, PK_VIEW, "Up/Down scroll  Esc close");
    free(it);
}

/* ---- menu bar (F10) and tabs row ---- */
static const struct { const char *title; int ids[24]; } menus[] = {
    { "File", { C_NEW, C_OPEN, C_PANEL, C_SAVE, C_SAVEAS, C_SAVEALL, C_RELOAD, C_CLOSE, C_QUIT } },
    { "Edit", { C_UNDO, C_REDO, C_CUT, C_COPY, C_PASTE, C_SELALL, C_SELLINE, C_MARK, C_CUTLINE, C_DUP, C_LUP,
                C_LDOWN, C_COMMENT, C_INDENT, C_DEDENT, C_DWL, C_DWR, C_TRIM, C_SORT, C_UPPER, C_LOWER, C_DATE } },
    { "Find", { C_FIND, C_FNEXT, C_FPREV, C_REPL, C_GOTO, C_BRACKET } },
    { "Tabs", { C_NEWTAB, C_NEXTB, C_PREVB, C_BUFS, C_TABL, C_TABR, C_CLOSE, C_CLOSEOTH } },
    { "View", { C_FONTUP, C_FONTDN, C_PANEL, C_MDVIEW, C_TOPBAR, C_NUMS, C_WRAP, C_SYNTAX, C_TABW, C_INDMODE,
                C_AUTOIND, C_CRLF, C_KEYS, C_PALETTE, C_INFO } },
    { "Run", { C_RUN, C_SETRUN, C_SHELL } },
};
#define NMENUS (int)(sizeof menus / sizeof menus[0])
static const char menu_hot[] = { 0, 0, 1, 0, 0, 0 };   /* letter index of each menu's key: Find = i */
static int m_on, m_menu, m_sel, m_top;

int menu_active(void) { return m_on; }

#define TABS_MENU 3
static int menu_nfix(int m) { int n = 0; while (n < 24 && menus[m].ids[n]) n++; return n; }
/* the Tabs menu also lists every open tab, to jump straight to one */
static int menu_n(int m) { return menu_nfix(m) + (m == TABS_MENU ? nb : 0); }

static void menu_item(int m, int i, const char **name, const char **keys)
{
    int f = menu_nfix(m);
    if (i < f) { int c = cmd_at(menus[m].ids[i]); *name = cmds[c].name; *keys = cmds[c].keys; return; }
    static char nm[96];
    i -= f;
    snprintf(nm, sizeof nm, "%s %d  %s", i == cb ? ">" : " ", i + 1, bname(B[i]));
    *name = nm;
    *keys = buf_dirty(B[i]) ? "unsaved" : "";
}
static int menu_x(int m) { int x = 3; for (int i = 0; i < m; i++) x += strlen(menus[i].title) + 1; return x; }

static int tab_w(int i)
{
    int w = strwidth(bname(B[i]));
    if (w > 16) w = 16;
    return w + 2 + buf_dirty(B[i]);
}

/* row 0: key label + menu titles; the tab keys on the right while there is room */
void menubar_row(Abuf *a)
{
    int C = chrome_w(0);
    /* key label first, so it is plain which key opens the menu (no mouse on the CardputerZero) */
    ab_str(a, m_on ? "\033[0;1;38;5;16;48;5;214mF10" : "\033[0;1;38;5;16;48;5;250mF10");
    int w = 3;
    for (int i = 0; i < NMENUS && w < C; i++) {
        int hl = m_on && i == m_menu;
        ab_str(a, hl ? "\033[0;1;38;5;255;48;5;25m " : "\033[0;38;5;252;48;5;238m ");
        w++;
        /* the orange letter is a key only while the menu is open, so only show it then */
        const char *t = menus[i].title;
        int h = menu_hot[i], len = strlen(t);
        for (int j = 0; j < len && w < C; j++, w++) {
            if (j == h && m_on && !hl) ab_str(a, "\033[1;4;38;5;214m");
            ab_add(a, t + j, 1);
            if (j == h && m_on && !hl) ab_str(a, "\033[22;24;38;5;252m");
        }
    }
    if (w < C) { ab_str(a, m_on && m_menu == NMENUS - 1 ? "\033[0;1;38;5;255;48;5;25m " : "\033[0;48;5;238m "); w++; }
    const char *hint = m_on ? "Enter run  Esc close" : "Alt+H Alt+J tabs";
    int hw = strlen(hint);
    ab_str(a, "\033[0;38;5;245;48;5;238m");
    if (C - w >= hw + 2) { while (w < C - hw - 1) { ab_add(a, " ", 1); w++; } ab_str(a, hint); w += hw; }
    while (w < C) { ab_add(a, " ", 1); w++; }
}

/* row 1: the open tabs, scrolled to keep the current one in view; "<2" / "3>" = tabs hidden on that side */
static int t_first;

void tabs_row(Abuf *a)
{
    int w = 0, C = chrome_w(1);
    if (t_first > cb) t_first = cb;
    if (t_first >= nb) t_first = 0;
    for (;;) {                       /* scroll right until the current tab fits */
        int t = t_first ? 3 : 0;
        for (int i = t_first; i <= cb; i++) t += tab_w(i);
        if (cb + 1 < nb) t += 3;
        if (t <= C || t_first == cb) break;
        t_first++;
    }
    if (t_first) { ab_fmt(a, "\033[0;1;38;5;214;48;5;236m<%d ", t_first); w += 2 + snprintf(NULL, 0, "%d", t_first); }
    int i;
    for (i = t_first; i < nb && w < C; i++) {
        int cur = i == cb, tw = tab_w(i), right = nb - i - 1;
        int need = right ? 2 + snprintf(NULL, 0, "%d", right) : 0;
        if (i != cb && w + tw > C - need) break;
        ab_str(a, cur ? "\033[0;1;38;5;255;48;5;24m " : "\033[0;38;5;248;48;5;236m ");
        w++;
        char nm[64];
        snprintf(nm, sizeof nm, "%s", bname(B[i]));
        int lim = C - w - buf_dirty(B[i]) - 1;
        if (lim > 15) lim = 15;
        if (strwidth(nm) > lim + 1 && lim > 0) { w += ab_trunc(a, nm, lim); ab_str(a, "~"); w++; }
        else w += ab_trunc(a, nm, C - w);
        if (buf_dirty(B[i]) && w < C) { ab_str(a, cur ? "\033[38;5;214m*" : "\033[38;5;172m*"); w++; }
        if (w < C) { ab_add(a, " ", 1); w++; }
    }
    int right = nb - i;
    ab_str(a, "\033[0;48;5;236m");
    int rw = right ? 2 + snprintf(NULL, 0, "%d", right) : 0;
    while (w < C - rw) { ab_add(a, " ", 1); w++; }
    if (right && w + rw <= C) { ab_fmt(a, "\033[1;38;5;214m %d>", right); w += rw; }
}

void menu_overlay(void)
{
    if (!m_on) return;
    int n = menu_n(m_menu), nw = 0, kw = 0;
    const char *name, *keys;
    for (int i = 0; i < n; i++) {
        menu_item(m_menu, i, &name, &keys);
        int a = strwidth(name), b = strwidth(keys);
        if (a > nw) nw = a;
        if (b > kw) kw = b;
    }
    int w = 1 + nw + (kw ? 2 + kw : 0) + 1;
    if (w > C) w = C;
    int x = menu_x(m_menu) * C / CW;       /* menu titles are in the small font, the list in the big one */
    if (x + w > C) x = C - w;
    int y0 = Z.top > 1 && C != CW ? Z.top : 1;
    int H = R - 1 - y0;
    if (m_sel < m_top) m_top = m_sel;
    if (m_sel >= m_top + H) m_top = m_sel - H + 1;
    static Abuf a;
    for (int r = 0; r < H && m_top + r < n; r++) {
        int i = m_top + r;
        menu_item(m_menu, i, &name, &keys);
        a.n = 0;
        int cur = i == m_sel, tab = i >= menu_nfix(m_menu);
        ab_str(&a, cur ? "\033[0;38;5;255;48;5;25m " : tab ? "\033[0;38;5;153;48;5;236m " : "\033[0;38;5;252;48;5;238m ");
        int u = 1 + ab_trunc(&a, name, w - 2);
        int kk = keys[0] ? strwidth(keys) : 0;
        if (kk && u + 2 + kk <= w - 1) {
            for (; u < w - 1 - kk; u++) ab_add(&a, " ", 1);
            ab_str(&a, cur ? "\033[38;5;153m" : "\033[38;5;245m");
            u += ab_trunc(&a, keys, kk);
        }
        for (; u < w; u++) ab_add(&a, " ", 1);
        scr_put(y0 + r, x, &a);
    }
    if (m_top + H < n) {          /* more below */
        a.n = 0;
        ab_str(&a, "\033[0;1;38;5;214;48;5;238mv");
        scr_put(y0 + H - 1, x, &a);
    }
}

static void run_cmd(int id);

static void menu_run(int which)
{
    m_on = 1; m_menu = which; m_sel = 0; m_top = 0;
    int id = 0;
    scr_invalidate();
    for (;;) {
        draw();
        int k = getkey();
        if (k == K_RESIZE) { get_size(); scr_invalidate(); continue; }
        if (k == K_HUP) break;
        int n = menu_n(m_menu);
        if (k == K_ESC || k == K_F10 || k == CTRL('c') || k == CTRL('q') || k == (KM_ALT | 'e')) break;
        else if (k == K_LEFT || k == (KM_SHIFT | K_TAB)) { m_menu = (m_menu + NMENUS - 1) % NMENUS; m_sel = m_top = 0; }
        else if (k == K_RIGHT || k == K_TAB) { m_menu = (m_menu + 1) % NMENUS; m_sel = m_top = 0; }
        else if (k == K_UP) m_sel = (m_sel + n - 1) % n;
        else if (k == K_DOWN) m_sel = (m_sel + 1) % n;
        else if (k == K_PGUP || k == K_HOME) m_sel = 0;
        else if (k == K_PGDN || k == K_END) m_sel = n - 1;
        else if (k == K_ENTER) {
            if (m_sel < menu_nfix(m_menu)) id = menus[m_menu].ids[m_sel];
            else cb = m_sel - menu_nfix(m_menu);
            break;
        }
        else if (k < 128 && isalpha(k)) {
            for (int i = 0; i < NMENUS; i++)
                if (tolower(menus[i].title[(int)menu_hot[i]]) == tolower(k)) { m_menu = i; m_sel = m_top = 0; break; }
        }
    }
    m_on = 0;
    scr_invalidate();
    if (id) run_cmd(id);
}

static void run_cmd(int id);

static void c_palette(void)
{
    Item it[NCMDS];
    for (int i = 0; i < NCMDS; i++) it[i] = (Item){ (char *)cmds[i].name, cmds[i].keys, cmds[i].id };
    char f[128] = "";
    int r = pick("Command:", it, NCMDS, 0, f, 0, "Enter run  type to filter  Esc");
    if (r >= 0) run_cmd(it[r].tag);
}

static void run_cmd(int id)
{
    Buf *b = CB;
    switch (id) {
    case C_SAVE: save_buf(b, 0); break;
    case C_SAVEAS: save_as(b); break;
    case C_SAVEALL: { int k = 0; for (int i = 0; i < nb; i++) if (buf_dirty(B[i])) { cb = i; k += save_buf(B[i], 0); } set_msg(0, "Saved %d files", k); break; }
    case C_OPEN: c_open(); break;
    case C_NEW: { Buf *n = buf_new(); buf_setup(n); cb = add_buf(n); set_msg(0, "New file"); break; }
    case C_CLOSE:
        if (!confirm_close(cb)) break;
        if (nb == 1) { pos_remember(b); pos_save(); close_buf(0); session_write(); term_restore(); exit(0); }
        close_buf(cb);
        break;
    case C_QUIT: quit_all(); break;
    case C_BUFS: c_buflist(); break;
    case C_NEXTB: if (nb > 1) cb = (cb + 1) % nb; else set_msg(0, "Only one file open"); break;
    case C_PREVB: if (nb > 1) cb = (cb + nb - 1) % nb; else set_msg(0, "Only one file open"); break;
    case C_NEWTAB: run_cmd(C_NEW); break;
    case C_TABL: case C_TABR: {
        int j = id == C_TABL ? cb - 1 : cb + 1;
        if (j < 0 || j >= nb) break;
        Buf *t = B[cb]; B[cb] = B[j]; B[j] = t; cb = j;
        break;
    }
    case C_CLOSEOTH: {
        int k = 0;
        for (int i = nb - 1; i >= 0; i--) {
            if (i == cb) continue;
            if (!confirm_close(i)) break;
            close_buf(i);
            k++;
        }
        set_msg(0, "Closed %d tab%s", k, k == 1 ? "" : "s");
        break;
    }
    case C_RELOAD: c_reload(b); break;
    case C_UNDO: if (!buf_undo(b)) set_msg(0, "Nothing to undo"); b->sel = 0; break;
    case C_REDO: if (!buf_redo(b)) set_msg(0, "Nothing to redo"); b->sel = 0; break;
    case C_COPY: c_copy_impl(b, 0); break;
    case C_CUT: c_copy_impl(b, 1); break;
    case C_PASTE: c_paste(b); break;
    case C_SELALL: b->sel = 1; b->sy = 0; b->sx = 0; b->cy = b->n - 1; b->cx = b->ln[b->cy].len; break;
    case C_SELLINE: c_selline(b); break;
    case C_MARK:
        if (b->sel) { b->sel = 0; set_msg(0, "Selection off"); }
        else { b->sel = 2; b->sy = b->cy; b->sx = b->cx; set_msg(0, "Selecting: move with arrows, Esc to stop"); }
        break;
    case C_CUTLINE: b->sel = 0; c_copy_impl(b, 1); break;
    case C_DUP: c_dup(b); break;
    case C_LUP: c_moveline(b, -1); break;
    case C_LDOWN: c_moveline(b, 1); break;
    case C_COMMENT: c_comment(b); break;
    case C_INDENT: indent_lines(b, 1); break;
    case C_DEDENT: indent_lines(b, -1); break;
    case C_DWL: c_delword(b, -1); break;
    case C_DWR: c_delword(b, 1); break;
    case C_FIND: c_find(); break;
    case C_FNEXT: c_findnext(); break;
    case C_FPREV: c_findprev(); break;
    case C_REPL: c_replace(); break;
    case C_GOTO: c_goto(b); break;
    case C_BRACKET: { int y, x; if (bracket_target(b, &y, &x)) { b->cy = y; b->cx = x; } else set_msg(0, "No bracket here"); break; }
    case C_RUN: c_run(b, 0); break;
    case C_SETRUN: c_run(b, 1); break;
    case C_SHELL: c_shell(b); break;
    case C_NUMS: cfg.numbers = !cfg.numbers; cfg_save(); break;
    case C_WRAP: b->wrap = !b->wrap; b->left = 0; b->topsub = 0; set_msg(0, "Soft wrap %s", b->wrap ? "on" : "off"); break;
    case C_AUTOIND: cfg.autoindent = !cfg.autoindent; cfg_save(); set_msg(0, "Auto-indent %s", cfg.autoindent ? "on" : "off"); break;
    case C_SYNTAX: c_syntax(b); break;
    case C_TABW: c_tabwidth(); break;
    case C_INDMODE: b->expand = !b->expand; if (!b->expand) b->iw = cfg.tabw; set_msg(0, "Indent with %s", b->expand ? "spaces" : "tabs"); break;
    case C_CRLF: b->crlf = !b->crlf; b->saved_id = ~0u; set_msg(0, "Line endings: %s (save to apply)", b->crlf ? "CRLF" : "LF"); break;
    case C_TRIM: c_trim(b); break;
    case C_SORT: c_sort(b); break;
    case C_UPPER: c_case(b, 1); break;
    case C_LOWER: c_case(b, 0); break;
    case C_DATE: { char t[64]; time_t now = time(NULL); strftime(t, sizeof t, "%Y-%m-%d %H:%M", localtime(&now)); buf_begin(b, 0); type_text(b, t, strlen(t)); break; }
    case C_INFO: c_info(b); break;
    case C_KEYS: c_keyhelp(); break;
    case C_MENU: menu_run(0); break;
    case C_PALETTE: c_palette(); break;
    case C_PANEL: panel_toggle(); break;
    case C_MDVIEW: md_view(b); break;
    case C_FONTUP: case C_FONTDN:
        if (!in_zeroterm()) {     /* other terminals: plain or VT100 double size */
            int want = id == C_FONTUP;
            if (cfg.bigtext == want) { set_msg(0, want ? "Text is double size (the most outside zeroterm)" : "Text is normal size (your terminal's font: Ctrl -)"); break; }
            cfg.bigtext = want;
            cfg_save();
            get_size();
            scr_invalidate();
            if (want && !dbl) set_msg(1, "Screen too small for double-size text");
            else set_msg(0, want ? "Double size (lines shown twice? no support: Ctrl+1)" : "Normal size text");
            break;
        }
        if (!Z.on) { set_msg(1, "Text size needs zeroterm 0.1.12 or newer"); break; }
        if (id == C_FONTDN && !Z.n) { set_msg(0, "Text is already the menu size"); break; }
        zoom_request(Z.n + (id == C_FONTUP ? 1 : -1));
        break;
    case C_TOPBAR: cfg.menubar = !cfg.menubar; cfg_save(); zoom_request(cfg.textsize); scr_invalidate(); set_msg(0, "Menu/tabs rows %s (saved)", cfg.menubar ? "on" : "off"); break;
    }
}

/* movement with optional shift-selection */
static void move(Buf *b, int k, int shift)
{
    int sel_before = has_sel(b);
    if (shift && !b->sel) { b->sel = 1; b->sy = b->cy; b->sx = b->cx; }
    int key = KEY(k), ctrl = k & KM_CTRL;
    /* plain Left/Right with a selection collapses it */
    if (!shift && b->sel == 1 && sel_before && (key == K_LEFT || key == K_RIGHT) && !ctrl) {
        int y1, x1, y2, x2;
        sel_range(b, &y1, &x1, &y2, &x2);
        if (key == K_LEFT) { b->cy = y1; b->cx = x1; } else { b->cy = y2; b->cx = x2; }
        b->sel = 0;
        return;
    }
    if (!shift && b->sel == 1) b->sel = 0;
    switch (key) {
    case K_UP: mv_vert(b, -1); break;
    case K_DOWN: mv_vert(b, 1); break;
    case K_LEFT: if (ctrl) mv_word(b, -1); else mv_left(b); break;
    case K_RIGHT: if (ctrl) mv_word(b, 1); else mv_right(b); break;
    case K_HOME: if (ctrl) { b->cy = 0; b->cx = 0; } else mv_home(b); break;
    case K_END: if (ctrl) { b->cy = b->n - 1; } b->cx = b->ln[b->cy].len; break;
    case K_PGUP: page(b, -1); break;
    case K_PGDN: page(b, 1); break;
    }
}

static void handle_key(int k)
{
    Buf *b = CB;
    int key = KEY(k), shift = k & KM_SHIFT;
    thiscmd = 0;
    int vertical = 0;
    if (key >= K_UP && key <= K_PGDN && !(k & KM_ALT) && !((k & KM_CTRL) && (key == K_UP || key == K_DOWN))) {
        vertical = key == K_UP || key == K_DOWN || key == K_PGUP || key == K_PGDN;
        buf_begin(b, 0);
        b->lastkind = 0;
        move(b, k, shift);
        if (!vertical) b->want = -1;
        return;
    }
    b->want = -1;
    switch (k) {
    case K_ESC:
        if (b->sel) b->sel = 0;
        else if (s_show) s_show = 0;
        msg[0] = 0;
        return;
    case K_ENTER: c_enter(b); return;
    case KM_ALT | K_ENTER: buf_begin(b, 0); ins(b, "\n", 1); return;
    case K_BS: c_backspace(b); return;
    case K_DEL: c_delete(b); return;
    case K_TAB: c_tab(b); return;
    case KM_SHIFT | K_TAB: run_cmd(C_DEDENT); return;
    case K_PASTE: c_paste_text(b, pastebuf ? pastebuf : "", pastelen, 0); return;
    case CTRL('s'): run_cmd(C_SAVE); return;
    case KM_ALT | 'a': run_cmd(C_SAVEAS); return;
    case CTRL('o'): run_cmd(C_OPEN); return;
    case CTRL('n'): run_cmd(C_NEW); return;
    case CTRL('w'): run_cmd(C_CLOSE); return;
    case CTRL('q'): run_cmd(C_QUIT); return;
    case CTRL('e'): run_cmd(C_BUFS); return;
    case KM_ALT | '.': case KM_ALT | '>': case KM_CTRL | K_PGDN: run_cmd(C_NEXTB); return;
    case KM_ALT | ',': case KM_ALT | '<': case KM_CTRL | K_PGUP: run_cmd(C_PREVB); return;
    case KM_ALT | 'j': case KM_ALT | K_RIGHT: run_cmd(C_NEXTB); return;
    case KM_ALT | 'h': run_cmd(C_PREVB); return;
    case KM_ALT | 'J': case KM_ALT | KM_SHIFT | 'j': run_cmd(C_TABR); return;
    case KM_ALT | 'H': case KM_ALT | KM_SHIFT | 'h': run_cmd(C_TABL); return;
    case KM_ALT | 'l': run_cmd(C_NUMS); return;
    case KM_CTRL | '2': case KM_ALT | '2': case KM_ALT | '=': run_cmd(C_FONTUP); return;     /* zeroterm keeps these; other terminals send them */
    case KM_CTRL | '1': case KM_ALT | '1': case KM_ALT | '-': run_cmd(C_FONTDN); return;
    case KM_ALT | K_LEFT: run_cmd(C_PREVB); return;
    case KM_ALT | KM_SHIFT | K_RIGHT: run_cmd(C_TABR); return;
    case KM_ALT | KM_SHIFT | K_LEFT: run_cmd(C_TABL); return;
    case CTRL('z'): run_cmd(C_UNDO); return;
    case CTRL('y'): run_cmd(C_REDO); return;
    case CTRL('c'): run_cmd(C_COPY); return;
    case CTRL('x'): run_cmd(C_CUT); return;
    case CTRL('v'): run_cmd(C_PASTE); return;
    case CTRL('a'): run_cmd(C_SELALL); return;
    case CTRL('l'): run_cmd(C_SELLINE); return;
    case 0: case KM_ALT | 'm': run_cmd(C_MARK); return;
    case CTRL('k'): run_cmd(C_CUTLINE); return;
    case CTRL('d'): run_cmd(C_DUP); return;
    case KM_CTRL | K_UP: run_cmd(C_LUP); return;
    case KM_CTRL | K_DOWN: run_cmd(C_LDOWN); return;
    case KM_ALT | '/': case CTRL('_'): run_cmd(C_COMMENT); return;
    case KM_ALT | K_BS: run_cmd(C_DWL); return;
    case KM_ALT | 'd': run_cmd(C_DWR); return;
    case KM_ALT | 'b': move(b, KM_CTRL | K_LEFT, 0); return;
    case CTRL('f'): run_cmd(C_FIND); return;
    case K_F3: run_cmd(C_FNEXT); return;
    case KM_SHIFT | K_F3: run_cmd(C_FPREV); return;
    case CTRL('r'): run_cmd(C_REPL); return;
    case CTRL('g'): run_cmd(C_GOTO); return;
    case CTRL(']'): case KM_ALT | ']': run_cmd(C_BRACKET); return;
    case K_F5: case KM_ALT | 'r': run_cmd(C_RUN); return;
    case KM_SHIFT | K_F5: run_cmd(C_SETRUN); return;
    case KM_ALT | 'x': case KM_ALT | '|': case KM_ALT | '!': run_cmd(C_SHELL); return;
    case KM_ALT | 'w': run_cmd(C_WRAP); return;
    case CTRL('p'): case K_F2: c_palette(); return;
    case K_F10: case K_F9: case KM_ALT | 'e': run_cmd(C_MENU); return;
    case CTRL('b'): run_cmd(C_PANEL); return;
    case K_F4: run_cmd(C_MDVIEW); return;
    case K_F1: run_cmd(C_KEYS); return;
    case K_INS: return;
    }
    if (k >= 32 && k < 0x110000) type_char(b, k);
}

static void usage(void)
{
    printf("zedit %s - small text editor for the CardputerZero (zeroeditor)\n"
           "usage: zedit [+LINE] [file[:line[:col]]]...   (- reads stdin)\n"
           "  Ctrl+P commands/help, Ctrl+S save, Ctrl+Q quit, Ctrl+O open\n", ZE_VERSION);
}

int main(int argc, char **argv)
{
    if (!setlocale(LC_CTYPE, "C.UTF-8")) setlocale(LC_CTYPE, "");
    paths_init();
    cfg_load();
    pos_load();
    int line = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(); return 0; }
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) { printf("zedit %s\n", ZE_VERSION); return 0; }
    }
    if (!isatty(1)) { fprintf(stderr, "zedit: stdout is not a terminal\n"); return 1; }
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-")) continue;
        Buf *b = buf_new();
        Abuf in = { 0 };
        char t[4096];
        ssize_t k;
        while ((k = read(0, t, sizeof t)) > 0) ab_add(&in, t, k);
        if (in.n) {
            int n = in.n;
            if (in.s[n - 1] == '\n') n--;
            buf_insert(b, 0, 0, in.s, n, NULL, NULL);
            for (int j = 0; j < b->un.n; j++) free(b->un.v[j].text);
            b->un.n = 0;
        }
        free(in.s);
        buf_setup(b);
        add_buf(b);
        int fd = open("/dev/tty", O_RDWR);
        if (fd < 0) { fprintf(stderr, "zedit: no terminal\n"); return 1; }
        dup2(fd, 0);
        close(fd);
        break;
    }
    if (!isatty(0)) { fprintf(stderr, "zedit: stdin is not a terminal\n"); return 1; }

    struct sigaction sa = { 0 };
    sa.sa_handler = on_sig;
    sigaction(SIGWINCH, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGINT, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    get_size();
    term_raw();         /* before loading: keys typed meanwhile must not be echoed or held in a line */

    int restored = 0, unsaved = 0, busy = 0;
    if (cfg.session) {
        if (session_init(statedir)) restored = session_load(&unsaved);
        else busy = 1;
    }
    if (restored) set_msg(0, "Restored %d file%s%s", restored, restored > 1 ? "s" : "",
                          unsaved ? (unsaved > 1 ? ", some unsaved" : ", 1 unsaved") : "");

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '+' && a[1]) { line = atoi(a + 1); continue; }
        if (!strcmp(a, "-")) continue;
        int l = line, c = 0;
        char p[PATH_MAX];
        snprintf(p, sizeof p, "%s", a);
        struct stat st;
        if (stat(p, &st) < 0) {      /* file:line[:col] */
            char *c1 = strrchr(p, ':');
            if (c1 && c1[1] && strspn(c1 + 1, "0123456789") == strlen(c1 + 1)) {
                int v = atoi(c1 + 1);
                *c1 = 0;
                char *c2 = strrchr(p, ':');
                if (c2 && c2[1] && strspn(c2 + 1, "0123456789") == strlen(c2 + 1) && stat(p, &st) < 0) { *c2 = 0; l = atoi(c2 + 1); c = v; }
                else l = v;
            }
        } else if (S_ISDIR(st.st_mode)) {
            if (!nb) { add_buf(buf_new()); buf_setup(B[0]); }
            char *f = browse(p);
            if (f) { open_file(f, 0, 0); free(f); }
            continue;
        }
        open_file(p, l, c);
        line = 0;
    }
    if (!nb) {
        Buf *b = buf_new();
        buf_setup(b);
        add_buf(b);
        if (argc <= 1) {
            char *f = browse(start_dir());
            if (f) { open_file(f, 0, 0); free(f); }
        }
    }
    if (cb >= nb) cb = nb - 1;
    /* no useful current folder (launcher starts us in /usr/share/APPLaunch): work from home */
    if (chdir(start_dir())) {}
    if (busy) set_msg(0, "Another zedit has the session: this one won't autosave");
    if (!msg[0]) set_msg(0, cfg.menubar ? "F10 menu  F1 help  Ctrl+Q quit" : "Menu/tabs rows hidden: F10 > View > Toggle to show");
    /* autosave the session after 1 s without keys, and at least every 5 s while typing */
    struct timespec t0 = { 0 }, t1;
    int pending = sess_on;
    for (;;) {
        if (g_hup) emergency_save();
        int slept = 0;
        for (int i = 0; i < nb; i++) if (i != cb && !B[i]->pack) { buf_sleep(B[i]); slept = 1; }
        if (slept) malloc_trim(0);     /* RAM: tabs not on screen pack up; give the freed pages back */
        draw();
        int k = pending ? getkey_wait(1000) : getkey();
        if (k == K_HUP) emergency_save();
        if (k == K_IDLE) { session_write(); pending = 0; continue; }
        if (k == K_RESIZE) { get_size(); scr_invalidate(); continue; }
        if (sess_on) {
            clock_gettime(CLOCK_MONOTONIC, &t1);
            if (!pending) { pending = 1; t0 = t1; }
            else if (t1.tv_sec - t0.tv_sec >= 5) { session_write(); t0 = t1; }
        }
        msg[0] = 0;
        msg_err = 0;
        if (!(panel_focused() && panel_key(k))) handle_key(k);
        lastcmd = thiscmd;
        if (cb >= nb) cb = nb - 1;
        clampc(CB);
    }
}

/* Prompt line, yes/no questions, list picker and file browser */
#include "ze.h"
#include <dirent.h>
#include <ctype.h>
#include <limits.h>

struct Prompt P;

void set_msg(int err, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    msg_err = err;
}

/* ---- history per prompt label ---- */
#define HMAX 16
static struct { const char *label; char *v[HMAX]; int n; } hist[8];

static void hist_add(const char *label, const char *s)
{
    if (!*s) return;
    int h = 0;
    while (h < 8 && hist[h].label && strcmp(hist[h].label, label)) h++;
    if (h == 8) h = 7;
    hist[h].label = label;
    for (int i = 0; i < hist[h].n; i++)
        if (!strcmp(hist[h].v[i], s)) {
            char *t = hist[h].v[i];
            memmove(hist[h].v + i, hist[h].v + i + 1, (hist[h].n - i - 1) * sizeof(char *));
            hist[h].v[hist[h].n - 1] = t;
            return;
        }
    if (hist[h].n == HMAX) { free(hist[h].v[0]); memmove(hist[h].v, hist[h].v + 1, (HMAX - 1) * sizeof(char *)); hist[h].n--; }
    hist[h].v[hist[h].n++] = xstrdup(s);
}

static void p_set(const char *s)
{
    int n = strlen(s);
    if (n > (int)sizeof P.buf - 1) n = sizeof P.buf - 1;
    memcpy(P.buf, s, n);
    P.buf[n] = 0;
    P.len = P.cur = n;
}

int prompt(const char *label, char *out, int cap, int (*cb)(int key))
{
    P.active = 1;
    P.label = label;
    P.bad = 0;
    p_set(out);
    P.fresh = 1;
    int h = 0, hpos;
    while (h < 8 && hist[h].label && strcmp(hist[h].label, label)) h++;
    hpos = h < 8 && hist[h].label ? hist[h].n : 0;
    int ok = 0;
    for (;;) {
        draw();
        int k = getkey();
        if (k == K_RESIZE) { get_size(); scr_invalidate(); continue; }
        if (k == K_HUP) break;
        if (k == K_ESC || k == CTRL('c') || k == CTRL('q')) break;
        if (k == K_ENTER) {
            int n = P.len < cap - 1 ? P.len : cap - 1;
            memcpy(out, P.buf, n);
            out[n] = 0;
            hist_add(label, out);
            ok = 1;
            break;
        }
        if (cb && cb(k)) continue;
        int changed = 0;
        if (k == K_PASTE || k == CTRL('v')) {
            char t[512];
            int n = prompt_paste(k, t, sizeof t);
            if (P.fresh) { P.len = P.cur = 0; P.buf[0] = 0; }
            if (P.len + n < (int)sizeof P.buf - 1) {
                memmove(P.buf + P.cur + n, P.buf + P.cur, P.len - P.cur + 1);
                memcpy(P.buf + P.cur, t, n);
                P.len += n;
                P.cur += n;
                changed = 1;
            }
        } else if (k == K_BS) {
            if (P.fresh) { P.len = P.cur = 0; P.buf[0] = 0; changed = 1; }
            else if (P.cur > 0) {
                int p = u8_prev(P.buf, P.cur);
                memmove(P.buf + p, P.buf + P.cur, P.len - P.cur + 1);
                P.len -= P.cur - p;
                P.cur = p;
                changed = 1;
            }
        } else if (k == K_DEL) {
            if (P.cur < P.len) {
                int e = u8_next(P.buf, P.len, P.cur);
                memmove(P.buf + P.cur, P.buf + e, P.len - e + 1);
                P.len -= e - P.cur;
                changed = 1;
            }
        } else if (k == K_LEFT) P.cur = u8_prev(P.buf, P.cur);
        else if (k == K_RIGHT) P.cur = u8_next(P.buf, P.len, P.cur);
        else if (k == K_HOME || k == CTRL('a')) P.cur = 0;
        else if (k == K_END || k == CTRL('e')) P.cur = P.len;
        else if (k == CTRL('u')) { P.len = P.cur = 0; P.buf[0] = 0; changed = 1; }
        else if ((k == K_UP || k == K_DOWN) && h < 8 && hist[h].label) {
            hpos += k == K_UP ? -1 : 1;
            if (hpos < 0) hpos = 0;
            if (hpos >= hist[h].n) { hpos = hist[h].n; p_set(""); }
            else p_set(hist[h].v[hpos]);
            changed = 1;
        } else if (k == K_TAB || (k >= 32 && k < 0x110000)) {
            if (P.fresh) { P.len = P.cur = 0; P.buf[0] = 0; }
            char t[4];
            int n = u8_enc(k, t);
            if (P.len + n < (int)sizeof P.buf - 1) {
                memmove(P.buf + P.cur + n, P.buf + P.cur, P.len - P.cur + 1);
                memcpy(P.buf + P.cur, t, n);
                P.len += n;
                P.cur += n;
                changed = 1;
            }
        } else continue;
        P.fresh = 0;
        if (changed && cb) cb(0);
    }
    P.active = 0;
    return ok;
}

/* one-key question in the status line; returns the chosen char or 0 */
int ask(const char *q, const char *choices)
{
    char t[300];
    snprintf(t, sizeof t, "%s ", q);
    P.active = 1;
    P.label = t;
    P.bad = 0;
    P.buf[0] = 0; P.len = P.cur = 0; P.fresh = 0;
    int r = 0;
    for (;;) {
        draw();
        int k = getkey();
        if (k == K_RESIZE) { get_size(); scr_invalidate(); continue; }
        if (k == K_HUP || k == K_ESC || k == CTRL('c')) break;
        if (k < 128 && strchr(choices, tolower(k))) { r = tolower(k); break; }
        if (k == K_ENTER && strchr(choices, '\r')) { r = '\r'; break; }
    }
    P.active = 0;
    return r;
}

/* ---- list picker ---- */
static int ci_find(const char *hay, const char *needle)
{
    int n = strlen(needle);
    if (!n) return 1;
    for (const char *p = hay; *p; p++)
        if (!strncasecmp(p, needle, n)) return 1;
    return 0;
}

static int matches(const char *text, const char *filter)
{
    char w[128];
    const char *p = filter;
    while (*p) {
        while (*p == ' ') p++;
        int n = 0;
        while (p[n] && p[n] != ' ' && n < 127) n++;
        if (!n) break;
        memcpy(w, p, n); w[n] = 0;
        if (!ci_find(text, w)) return 0;
        p += n;
    }
    return 1;
}

int pick(const char *title, Item *it, int n, int sel, char *filter, int flags, const char *hints)
{
    int *vis = xrealloc(NULL, (n + 1) * sizeof(int));
    int top = 0, flen = strlen(filter), result = -1;
    int want = sel;
    for (;;) {
        int nv = 0;
        for (int i = 0; i < n; i++)
            if ((flags & PK_NOFILTER) || matches(it[i].text, filter)) vis[nv++] = i;
        if (want >= 0) {
            sel = 0;
            for (int i = 0; i < nv; i++) if (vis[i] == want) sel = i;
            want = -1;
        }
        if (sel >= nv) sel = nv - 1;
        if (sel < 0) sel = 0;
        int y0 = Z.top > 1 && C != CW ? Z.top : 1;     /* zoomed: the list starts on the first big row */
        int H = R - 1 - y0;
        if (H < 1) H = 1;
        if (sel < top) top = sel;
        if (sel >= top + H) top = sel - H + 1;
        if (top > 0 && top + H > nv) top = nv - H > 0 ? nv - H : 0;

        static Abuf a;
        scr_begin();
        a.n = 0;
        ab_str(&a, "\033[0;1;38;5;214m");
        int C0 = C, C = chrome_w(0);
        int w = ab_trunc(&a, title, C);
        int fcx = w;
        if (!(flags & (PK_NOFILTER | PK_VIEW))) {
            ab_str(&a, "\033[0m ");
            w++;
            int fw = strwidth(filter);
            const char *f = filter;
            while (fw > C - w - 1 && *f) { uint32_t cp; int k = u8_dec(f, strlen(f), &cp); fw -= cwidth(cp); f += k; }
            w += ab_trunc(&a, f, C - w);
            fcx = w;
        } else if (nv) {
            char t[32];
            snprintf(t, sizeof t, " %d/%d", sel + 1, nv);
            ab_str(&a, "\033[0;38;5;244m");
            ab_trunc(&a, t, C - w);
        }
        scr_row(0, &a);
        C = C0;
        for (int r = 1; r < y0; r++) { a.n = 0; scr_row(r, &a); }
        for (int r = 0; r < H; r++) {
            a.n = 0;
            int i = top + r;
            if (i < nv) {
                Item *x = &it[vis[i]];
                int cur = i == sel && !(flags & PK_VIEW);
                ab_str(&a, cur ? "\033[0;38;5;255;48;5;25m" : "\033[0m");
                int hw = x->hint && *x->hint ? strwidth(x->hint) + 1 : 0;
                if (hw > C / 2) hw = 0;
                int tw = ab_trunc(&a, x->text, C - hw);
                for (; tw < C - hw; tw++) ab_add(&a, " ", 1);
                if (hw) {
                    ab_str(&a, cur ? "\033[38;5;153m " : "\033[38;5;244m ");
                    ab_trunc(&a, x->hint, hw - 1);
                }
            } else if (!nv && r == 0) {
                ab_str(&a, "\033[0;38;5;244m");
                ab_trunc(&a, (flags & PK_NEW) && flen ? "(no match - Enter creates it)" : "(nothing)", C);
            }
            scr_row(y0 + r, &a);
        }
        a.n = 0;
        ab_str(&a, "\033[0;38;5;250;48;5;237m");
        C = chrome_w(R - 1);
        int hw = ab_trunc(&a, hints, C);
        for (; hw < C; hw++) ab_add(&a, " ", 1);
        scr_row(R - 1, &a);
        scr_end((flags & (PK_NOFILTER | PK_VIEW)) ? R - 1 : 0, (flags & (PK_NOFILTER | PK_VIEW)) ? C - 1 : fcx);
        C = C0;

        int k = getkey();
        if (k == K_RESIZE) { get_size(); scr_invalidate(); continue; }
        if (k == K_HUP || k == K_ESC || k == CTRL('c') || k == CTRL('q') || ((flags & PK_VIEW) && (k == 'q' || k == K_ENTER))) break;
        if (k == K_UP || k == (KM_SHIFT | K_TAB) || k == CTRL('p')) { if (flags & PK_VIEW) top = top > 0 ? top - 1 : 0, sel = top; else sel--; }
        else if (k == K_DOWN || k == K_TAB || k == CTRL('n')) { if (flags & PK_VIEW) { if (top + H < nv) top++; sel = top + H - 1; } else sel++; }
        else if (k == K_PGUP) { sel -= H; top -= H; if (top < 0) top = 0; }
        else if (k == K_PGDN) { sel += H; if (top + H < nv) top += H; }
        else if (k == K_HOME || k == (KM_CTRL | K_HOME)) sel = top = 0;
        else if (k == K_END || k == (KM_CTRL | K_END)) sel = nv - 1;
        else if (k == K_ENTER) {
            if (nv) { result = vis[sel]; break; }
            if ((flags & PK_NEW) && flen) { result = -3; break; }
        } else if (k == K_BS) {
            if (flen) {
                flen = u8_prev(filter, flen);
                filter[flen] = 0;
                sel = 0;
            } else if (flags & PK_UP) { result = -2; break; }
        } else if (k == CTRL('u')) { flen = 0; filter[0] = 0; }
        else if ((flags & PK_UP) && (k == (KM_ALT | 'd') || k == (KM_ALT | 'h'))) { result = -4; break; }
        else if (!(flags & (PK_NOFILTER | PK_VIEW)) && k >= 32 && k < 0x110000 && flen < 120) {
            flen += u8_enc(k, filter + flen);
            filter[flen] = 0;
            sel = 0;
            top = 0;
        } else if ((flags & PK_VIEW) && k == ' ') { if (top + H < nv) top += H; }
    }
    free(vis);
    scr_invalidate();
    return result;
}

/* ---- file browser ---- */
typedef struct { char *name; int dir; off_t size; } Ent;

static int ent_cmp(const void *a, const void *b)
{
    const Ent *x = a, *y = b;
    if (!strcmp(x->name, "..")) return -1;
    if (!strcmp(y->name, "..")) return 1;
    if (x->dir != y->dir) return y->dir - x->dir;
    return strcasecmp(x->name, y->name);
}

static void human(off_t n, char *o, int cap)
{
    if (n < 1024) snprintf(o, cap, "%d", (int)n);
    else if (n < 1024 * 1024) snprintf(o, cap, "%.1fK", n / 1024.0);
    else if (n < 1024LL * 1024 * 1024) snprintf(o, cap, "%.1fM", n / 1048576.0);
    else snprintf(o, cap, "%.1fG", n / 1073741824.0);
}

static void path_join(char *o, int cap, const char *dir, const char *name)
{
    if (name[0] == '/') snprintf(o, cap, "%s", name);
    else if (name[0] == '~' && (name[1] == '/' || !name[1])) snprintf(o, cap, "%s%s", getenv("HOME") ? getenv("HOME") : "", name + 1);
    else if (!strcmp(dir, "/")) snprintf(o, cap, "/%s", name);
    else snprintf(o, cap, "%s/%s", dir, name);
}

/* folder the browser starts in: the current one, or home when there is no
 * useful current folder (started from the launcher, cwd deleted, "/") */
const char *start_dir(void)
{
    static char cwd[PATH_MAX];
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/";
    if (!getcwd(cwd, sizeof cwd) || !strcmp(cwd, "/") || !strncmp(cwd, "/usr/share/APPLaunch", 20) || access(cwd, R_OK | X_OK))
        return home;
    return cwd;
}

char *browse(const char *start)
{
    char dir[PATH_MAX], tmp[PATH_MAX * 2], filter[128] = "";
    if (!realpath(start && *start ? start : ".", dir)) {
        if (!getcwd(dir, sizeof dir)) strcpy(dir, "/");
    }
    static int hidden;
    char *came_from = NULL;
    for (;;) {
        DIR *d = opendir(dir);
        Ent *e = NULL;
        int n = 0, cap = 0;
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (!strcmp(de->d_name, ".")) continue;
                if (!strcmp(de->d_name, "..") && !strcmp(dir, "/")) continue;
                if (de->d_name[0] == '.' && strcmp(de->d_name, "..") && !hidden) continue;
                struct stat st;
                path_join(tmp, sizeof tmp, dir, de->d_name);
                int isdir = 0;
                off_t sz = 0;
                if (!stat(tmp, &st)) { isdir = S_ISDIR(st.st_mode); sz = st.st_size; }
                if (n == cap) e = xrealloc(e, (cap = cap ? cap * 2 : 64) * sizeof(Ent));
                e[n++] = (Ent){ xstrdup(de->d_name), isdir, sz };
            }
            closedir(d);
        }
        qsort(e, n, sizeof(Ent), ent_cmp);
        Item *it = xrealloc(NULL, (n + 1) * sizeof(Item));
        char (*hints)[16] = xrealloc(NULL, (n + 1) * 16);
        int sel = 0;
        for (int i = 0; i < n; i++) {
            int l = strlen(e[i].name);
            it[i].text = xrealloc(NULL, l + 2);
            memcpy(it[i].text, e[i].name, l);
            if (e[i].dir) it[i].text[l++] = '/';
            it[i].text[l] = 0;
            if (e[i].dir) hints[i][0] = 0;
            else human(e[i].size, hints[i], 16);
            it[i].hint = hints[i];
            if (came_from && !strcmp(e[i].name, came_from)) sel = i;
        }
        free(came_from);
        came_from = NULL;
        char title[PATH_MAX + 8];
        const char *home = getenv("HOME");
        if (home && *home && !strncmp(dir, home, strlen(home)) && (dir[strlen(home)] == '/' || !dir[strlen(home)]))
            snprintf(title, sizeof title, "~%s/", dir + strlen(home));
        else snprintf(title, sizeof title, "%s%s", dir, strcmp(dir, "/") ? "/" : "");
        int r = pick(title, it, n, sel, filter, PK_UP | PK_NEW,
                     "Enter open  Bksp up  Alt+D dotfiles  Esc");
        char *res = NULL;
        int done = 0;
        if (r == -1) done = 1;
        else if (r == -4) { hidden = !hidden; if (n) came_from = xstrdup(e[sel].name); }
        else if (r == -2) {
            char *s = strrchr(dir, '/');
            if (s && s[1]) { came_from = xstrdup(s + 1); if (s == dir) s[1] = 0; else *s = 0; }
        } else if (r == -3) {
            path_join(tmp, sizeof tmp, dir, filter);
            struct stat st;
            if (!stat(tmp, &st) && S_ISDIR(st.st_mode)) { if (!realpath(tmp, dir)) {} }
            else { res = xstrdup(tmp); done = 1; }
        } else if (e[r].dir) {
            if (!strcmp(e[r].name, "..")) {
                char *s = strrchr(dir, '/');
                if (s) { came_from = xstrdup(s + 1); if (s == dir) s[1] = 0; else *s = 0; }
            } else {
                path_join(tmp, sizeof tmp, dir, e[r].name);
                if (!realpath(tmp, dir)) snprintf(dir, sizeof dir, "%s", tmp);
            }
        } else {
            path_join(tmp, sizeof tmp, dir, e[r].name);
            res = xstrdup(tmp);
            done = 1;
        }
        if (r != -3 || !done) filter[0] = 0;
        for (int i = 0; i < n; i++) { free(e[i].name); free(it[i].text); }
        free(e); free(it); free(hints);
        if (done) { free(came_from); return res; }
    }
}

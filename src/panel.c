/* Files panel on the left: Ctrl+B shows/focuses/hides it */
#include "ze.h"
#include <dirent.h>
#include <limits.h>

typedef struct { char *name; int dir; } PEnt;
static char pdir[PATH_MAX];
static PEnt *pe;
static int pn, psel, ptop, shown, focus, hidden;
static char jump[64];
static int jlen;
static struct timespec jt;

int panel_shown(void) { return shown && C >= 30; }
int panel_focused(void) { return panel_shown() && focus; }
const char *panel_dir(void) { return pdir; }

int panel_w(void)
{
    int w = C * 3 / 10;
    return w < 12 ? 12 : w > 24 ? 24 : w;
}

static int pe_cmp(const void *a, const void *b)
{
    const PEnt *x = a, *y = b;
    if (x->dir != y->dir) return y->dir - x->dir;
    return strcasecmp(x->name, y->name);
}

void panel_refresh(void)
{
    char keep[NAME_MAX + 1] = "";
    if (psel < pn) snprintf(keep, sizeof keep, "%s", pe[psel].name);
    for (int i = 0; i < pn; i++) free(pe[i].name);
    pn = 0;
    if (!pdir[0]) snprintf(pdir, sizeof pdir, "%s", start_dir());
    DIR *d = opendir(pdir);
    int cap = 0;
    if (d) {
        struct dirent *e;
        char t[PATH_MAX * 2];
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (e->d_name[0] == '.' && !hidden) continue;
            snprintf(t, sizeof t, "%s/%s", strcmp(pdir, "/") ? pdir : "", e->d_name);
            struct stat st;
            int isdir = !stat(t, &st) && S_ISDIR(st.st_mode);
            if (pn == cap) pe = xrealloc(pe, (cap = cap ? cap * 2 : 64) * sizeof(PEnt));
            pe[pn++] = (PEnt){ xstrdup(e->d_name), isdir };
        }
        closedir(d);
    }
    qsort(pe, pn, sizeof(PEnt), pe_cmp);
    psel = 0;
    for (int i = 0; i < pn; i++) if (!strcmp(pe[i].name, keep)) psel = i;
}

void panel_set_dir(const char *dir, int refresh)
{
    char r[PATH_MAX];
    if (!dir || !*dir) return;
    if (realpath(dir, r)) snprintf(pdir, sizeof pdir, "%s", r);
    else snprintf(pdir, sizeof pdir, "%s", dir);
    ptop = 0;
    psel = pn;                         /* nothing to keep */
    if (refresh) panel_refresh();
}

/* folder of the current file, or the start folder */
static void follow_file(void)
{
    if (CB->path) {
        char d[PATH_MAX];
        snprintf(d, sizeof d, "%s", CB->path);
        char *s = strrchr(d, '/');
        if (s) { if (s == d) s[1] = 0; else *s = 0; }
        panel_set_dir(d, 0);
    } else if (!pdir[0]) panel_set_dir(start_dir(), 0);
}

void panel_focus(int on)
{
    focus = on;
    if (on) panel_refresh();
}

void panel_toggle(void)
{
    if (!shown) {
        if (!pdir[0]) follow_file();
        shown = 1;
        panel_focus(1);
        if (C < 30) set_msg(1, "Screen too narrow for the files panel");
    } else if (!focus) panel_focus(1);
    else shown = focus = 0;
    scr_invalidate();
}

int panel_is_shown_cfg(void) { return shown; }

void panel_show(int on)
{
    if (on && !pdir[0]) follow_file();
    if (on && !shown) panel_refresh();
    shown = on;
    if (!on) focus = 0;
    scr_invalidate();
}

void panel_row(Abuf *a, int r, int H)
{
    int W = panel_w();
    int body = H - 1;
    if (psel >= pn) psel = pn - 1;
    if (psel < 0) psel = 0;
    if (psel < ptop) ptop = psel;
    if (body > 0 && psel >= ptop + body) ptop = psel - body + 1;
    int w = 0;
    if (r == 0) {
        const char *home = getenv("HOME"), *name = strrchr(pdir, '/');
        char t[PATH_MAX];
        size_t hl = home ? strlen(home) : 0;
        if (hl && !strcmp(pdir, home)) snprintf(t, sizeof t, "~");
        else snprintf(t, sizeof t, "%s", name && name[1] ? name + 1 : pdir);
        ab_str(a, focus ? "\033[0;1;38;5;214;48;5;236m " : "\033[0;1;38;5;180;48;5;235m ");
        w = 1 + ab_trunc(a, t, W - 2);
        if (w < W - 1) { ab_str(a, "/"); w++; }
    } else {
        int i = ptop + r - 1;
        if (i < pn) {
            int cur = i == psel && focus;
            int open = 0;
            if (!pe[i].dir && CB->path) {
                const char *s = strrchr(CB->path, '/');
                open = s && !strcmp(s + 1, pe[i].name) && (int)(s - CB->path) == (int)strlen(pdir) - (pdir[1] == 0) &&
                       !strncmp(CB->path, pdir, s - CB->path);
            }
            ab_str(a, cur ? "\033[0;38;5;255;48;5;25m" : "\033[0;48;5;235m");
            ab_str(a, pe[i].dir ? (cur ? "\033[1m" : "\033[38;5;117m") : open ? "\033[1;38;5;229m" : (cur ? "" : "\033[38;5;250m"));
            ab_add(a, " ", 1);
            w = 1 + ab_trunc(a, pe[i].name, W - 1 - pe[i].dir);
            if (pe[i].dir && w < W) { ab_str(a, "/"); w++; }
        } else ab_str(a, "\033[0;48;5;235m");
    }
    while (w < W) { ab_add(a, " ", 1); w++; }
    ab_str(a, "\033[0;38;5;238m\xe2\x94\x82\033[0m");
}

static void go_up(void)
{
    char *s = strrchr(pdir, '/');
    if (!s || !s[1]) return;
    char from[NAME_MAX + 1];
    snprintf(from, sizeof from, "%s", s + 1);
    if (s == pdir) s[1] = 0; else *s = 0;
    ptop = 0;
    panel_refresh();
    for (int i = 0; i < pn; i++) if (!strcmp(pe[i].name, from)) psel = i;
}

static void path_of(char *o, int cap, const char *name) { snprintf(o, cap, "%s/%s", strcmp(pdir, "/") ? pdir : "", name); }

int panel_key(int k)
{
    int H = text_h() - 1;
    if (H < 1) H = 1;
    char t[PATH_MAX * 2];
    switch (k) {
    case K_UP: if (psel > 0) psel--; return 1;
    case K_DOWN: if (psel < pn - 1) psel++; return 1;
    case K_PGUP: psel -= H; if (psel < 0) psel = 0; return 1;
    case K_PGDN: psel += H; if (psel >= pn) psel = pn - 1; return 1;
    case K_HOME: psel = 0; return 1;
    case K_END: psel = pn - 1; return 1;
    case K_ESC: case K_TAB: focus = 0; return 1;
    case K_LEFT: case K_BS: go_up(); return 1;
    case KM_ALT | 'h': hidden = !hidden; panel_refresh(); set_msg(0, "Dotfiles %s", hidden ? "shown" : "hidden"); return 1;
    case CTRL('r'): panel_refresh(); return 1;
    case CTRL('n'): {
        char name[256] = "";
        if (!prompt("New file name:", name, sizeof name, NULL) || !name[0]) return 1;
        if (name[0] == '/') snprintf(t, sizeof t, "%s", name);
        else path_of(t, sizeof t, name);
        if (open_file(t, 0, 0)) focus = 0;
        return 1;
    }
    case K_RIGHT: case K_ENTER:
        if (!pn) return 1;
        path_of(t, sizeof t, pe[psel].name);
        if (pe[psel].dir) { panel_set_dir(t, 1); return 1; }
        if (k == K_ENTER && open_file(t, 0, 0)) focus = 0;
        return 1;
    }
    if (k > 32 && k < 0x110000) {             /* type to jump */
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec - jt.tv_sec > 1) jlen = 0;
        jt = now;
        if (jlen < (int)sizeof jump - 5) { jlen += u8_enc(k, jump + jlen); jump[jlen] = 0; }
        for (int i = 0; i < pn; i++) if (!strncasecmp(pe[i].name, jump, jlen)) { psel = i; break; }
        return 1;
    }
    return 0;
}

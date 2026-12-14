/* Layout (soft wrap, tabs, wide chars) and screen drawing with per-row diffing */
#include "ze.h"

/* ---- append buffer ---- */
void ab_add(Abuf *a, const char *s, int n)
{
    if (a->n + n + 1 > a->cap) {
        int c = a->cap ? a->cap : 256;
        while (c < a->n + n + 1) c *= 2;
        a->s = xrealloc(a->s, c);
        a->cap = c;
    }
    memcpy(a->s + a->n, s, n);
    a->n += n;
    a->s[a->n] = 0;
}

void ab_str(Abuf *a, const char *s) { ab_add(a, s, strlen(s)); }

void ab_fmt(Abuf *a, const char *fmt, ...)
{
    char t[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    ab_add(a, t, n < (int)sizeof t ? n : (int)sizeof t - 1);
}

/* append s cut to maxw cells; returns the width used */
int ab_trunc(Abuf *a, const char *s, int maxw)
{
    int w = 0, n = strlen(s);
    for (int i = 0; i < n;) {
        uint32_t cp;
        int k = u8_dec(s + i, n - i, &cp);
        int cw = cp == '\t' ? 1 : cwidth(cp);
        if (w + cw > maxw) break;
        if (cp < 32 || cp == 0xFFFFFFFF) ab_add(a, "?", 1), cw = 1;
        else ab_add(a, s + i, k);
        w += cw;
        i += k;
    }
    return w;
}

/* ---- screen with row diffing ---- */
static char **prev;
static int prevn;
static Abuf out;
static int full;

void scr_invalidate(void) { full = 1; }

/* dbl: logical body row r is two real rows (top and bottom half of double-size text) */
static int body_row(int r) { return dbl && r >= Z.top && r < R - Z.bot; }
static int phys(int r) { return !dbl || r < Z.top ? r : r >= R - Z.bot ? PR - (R - r) : Z.top + 2 * (r - Z.top); }

void scr_begin(void)
{
    out.n = 0;
    ab_str(&out, "\033[?25l");
    if (prevn != R) {
        for (int i = 0; i < prevn; i++) free(prev[i]);
        prev = xrealloc(prev, R * sizeof(char *));
        memset(prev, 0, R * sizeof(char *));
        prevn = R;
        full = 1;
    }
    if (full) {
        for (int i = 0; i < prevn; i++) { free(prev[i]); prev[i] = NULL; }
        ab_str(&out, "\033[0m\033[2J");
        for (int y = 0; y < PR; y++) ab_fmt(&out, "\033[%d;1H\033#5", y + 1);     /* line sizes back to normal */
        full = 0;
    }
}

void scr_row(int r, Abuf *a)
{
    if (r < 0 || r >= prevn) return;
    const char *s = a->n ? a->s : "";
    if (prev[r] && !strcmp(prev[r], s)) return;
    free(prev[r]);
    prev[r] = xstrdup(s);
    /* clear first: erasing after a full-width row would wipe its last cell */
    for (int h = 0; h <= body_row(r); h++) {
        ab_fmt(&out, "\033[%d;1H\033[0m\033[K", phys(r) + h + 1);
        if (body_row(r)) ab_str(&out, h ? "\033#4" : "\033#3");
        ab_add(&out, s, strlen(s));
        ab_str(&out, "\033[0m");
    }
}

/* draw over a row that scr_row already drew; the row is redrawn in full next time */
void scr_put(int r, int c, Abuf *a)
{
    if (r < 0 || r >= prevn) return;
    free(prev[r]);
    prev[r] = NULL;
    for (int h = 0; h <= body_row(r); h++) {
        ab_fmt(&out, "\033[%d;%dH", phys(r) + h + 1, c + 1);
        ab_add(&out, a->s ? a->s : "", a->n);
        ab_str(&out, "\033[0m");
    }
}

void scr_end(int cy, int cx)
{
    if (cy >= 0) ab_fmt(&out, "\033[%d;%dH\033[?25h", phys(cy) + 1, cx + 1);
    for (int o = 0; o < out.n;) {
        ssize_t w = write(1, out.s + o, out.n - o);
        if (w < 0) { if (errno == EINTR) continue; break; }
        o += w;
    }
}

/* ---- layout ---- */
int *rs;
static int rscap;

int gutter_w(Buf *b)
{
    if (!cfg.numbers) return 0;
    int d = 1, n = b->n;
    while (n >= 10) { n /= 10; d++; }
    return (d < 2 ? 2 : d) + 1;
}

/* screen areas: menu bar on row 0, files panel on the left */
int ui_y0, ui_x0;

void ui_layout(void)
{
    ui_y0 = cfg.menubar ? (C != CW ? Z.top : R >= 8 ? 2 : 1) : menu_active();   /* menu row, then the tabs row */
    ui_x0 = panel_shown() ? panel_w() + 1 : 0;
}

int text_h(void)
{
    int h = R - 1 - ui_y0;
    return h < 1 ? 1 : h;
}

int text_w(Buf *b)
{
    int w = C - ui_x0 - gutter_w(b);
    return w < 4 ? 4 : w;
}

int vcol(Line *l, int from, int to)
{
    int c = 0;
    for (int i = from; i < to;) {
        uint32_t cp;
        i += u8_dec(l->s + i, l->len - i, &cp);
        c += chw(cp, c);
    }
    return c;
}

/* byte index of the character covering column col of the row [from, to) */
int byte_at_col(Line *l, int from, int to, int col, int last)
{
    int c = 0, i = from, pi = from;
    while (i < to) {
        uint32_t cp;
        int k = u8_dec(l->s + i, l->len - i, &cp);
        int w = chw(cp, c);
        if (w && c + w > col) return i;
        c += w;
        pi = i;
        i += k;
        if (w) i = u8_next(l->s, l->len, pi);
    }
    if (last) return to;
    return pi;
}

static void rs_need(int n)
{
    if (n <= rscap) return;
    rscap = n + 64;
    rs = xrealloc(rs, rscap * sizeof(int));
}

/* fill rs[] with the start of each visual row of line y; returns the row count */
int layout(Buf *b, int y, int W)
{
    rs_need(1);
    rs[0] = 0;
    if (!b->wrap) return 1;
    Line *l = &b->ln[y];
    int cnt = 1, col = 0, start = 0, brk = -1;
    for (int i = 0; i < l->len;) {
        uint32_t cp;
        int k = u8_dec(l->s + i, l->len - i, &cp);
        int w = chw(cp, col);
        if (col + w > W && col > 0) {
            int ns = brk > start ? brk : i;
            rs_need(cnt + 1);
            rs[cnt++] = start = ns;
            brk = -1;
            col = vcol(l, ns, i);
            w = chw(cp, col);
            if (col + w > W && col > 0) {
                rs_need(cnt + 1);
                rs[cnt++] = start = i;
                col = 0;
                w = chw(cp, 0);
            }
        }
        col += w;
        i += k;
        if (cp == ' ' || cp == '\t') brk = i;
    }
    return cnt;
}

int cur_row(int x, int cnt)
{
    int r = cnt - 1;
    while (r > 0 && rs[r] > x) r--;
    return r;
}

void set_top_row(Buf *b, int row)
{
    if (!b->wrap) {
        b->top = b->cy - row < 0 ? 0 : b->cy - row;
        b->topsub = 0;
        return;
    }
    int W = text_w(b);
    int y = b->cy, sub = cur_row(b->cx, layout(b, b->cy, W));
    while (row > 0) {
        if (sub > 0) { sub--; row--; }
        else if (y > 0) { y--; sub = layout(b, y, W) - 1; row--; }
        else break;
    }
    b->top = y;
    b->topsub = sub;
}

/* screen row of the cursor, or -1 / H if above / below the view */
int cursor_screen_row(Buf *b)
{
    int H = text_h(), W = text_w(b);
    if (b->cy < b->top) return -1;
    if (!b->wrap) return b->cy - b->top;
    int r = cur_row(b->cx, layout(b, b->cy, W));
    if (b->cy == b->top) return r - b->topsub;
    if (b->cy - b->top > H) return H;
    int d = -b->topsub;
    for (int y = b->top; y < b->cy && d <= H; y++) d += layout(b, y, W);
    return d + r;
}

void scroll_fix(Buf *b)
{
    int H = text_h(), W = text_w(b);
    if (b->top >= b->n) { b->top = b->n - 1; b->topsub = 0; }
    if (!b->wrap) {
        b->topsub = 0;
        if (b->cy < b->top) b->top = b->cy;
        if (b->cy >= b->top + H) b->top = b->cy - H + 1;
        int col = vcol(&b->ln[b->cy], 0, b->cx);
        int m = W >= 24 ? 6 : 2;
        if (col < b->left) b->left = col - m < 0 ? 0 : col - m;
        if (col >= b->left + W) b->left = col - W + 1 + m;
        return;
    }
    b->left = 0;
    int tc = layout(b, b->top, W);
    if (b->topsub >= tc) b->topsub = tc - 1;
    int r = cur_row(b->cx, layout(b, b->cy, W));
    if (b->cy < b->top || (b->cy == b->top && r < b->topsub)) {
        b->top = b->cy;
        b->topsub = r;
        return;
    }
    if (cursor_screen_row(b) >= H) set_top_row(b, H - 1);
}

/* ---- colours ---- */
static const struct { short fg; char bold; } theme[H_COUNT] = {
    [H_NORM] = { -1, 0 }, [H_CMT] = { 245, 0 }, [H_STR] = { 150, 0 }, [H_NUM] = { 215, 0 },
    [H_KW] = { 211, 0 }, [H_TYPE] = { 80, 0 }, [H_PRE] = { 179, 0 }, [H_FUNC] = { 117, 0 },
    [H_CONST] = { 215, 0 }, [H_HEAD] = { 214, 1 }, [H_EMPH] = { 223, 0 }, [H_LINK] = { 75, 0 },
    [H_CODE] = { 150, 0 }, [H_ADD] = { 114, 0 }, [H_DEL] = { 203, 0 }, [H_HUNK] = { 75, 0 },
    [H_KEY] = { 117, 0 }, [H_TAG] = { 203, 0 }, [H_ATTR] = { 179, 0 }, [H_VAR] = { 180, 0 },
    [H_BAD] = { 196, 0 },
};
enum { BG_NONE, BG_SEL, BG_MATCH, BG_BRACKET };
static const short bgcol[] = { -1, 25, 94, 240 };

static void sgr(Abuf *a, int fg, int bg)
{
    ab_str(a, "\033[0");
    if (theme[fg].bold) ab_str(a, ";1");
    if (theme[fg].fg >= 0) ab_fmt(a, ";38;5;%d", theme[fg].fg);
    if (bgcol[bg] >= 0) ab_fmt(a, ";48;5;%d", bgcol[bg]);
    ab_str(a, "m");
}

void sgr_hl(Abuf *a, int fg, int bg)
{
    ab_str(a, "\033[0");
    if (theme[fg].bold) ab_str(a, ";1");
    if (theme[fg].fg >= 0) ab_fmt(a, ";38;5;%d", theme[fg].fg);
    if (bg >= 0) ab_fmt(a, ";48;5;%d", bg);
    ab_str(a, "m");
}

static unsigned char *fgv, *bgv;
static int fgcap;

/* draw bytes [from, to) of a line, skipping `left` columns, at most W cells */
static int render_seg(Abuf *a, Line *l, int from, int to, int left, int W)
{
    int col = 0, used = 0, cur = -1;
    for (int i = from; i < to;) {
        uint32_t cp;
        int k = u8_dec(l->s + i, l->len - i, &cp);
        int w = chw(cp, col), c0 = col;
        col += w;
        if (col <= left && w) { i += k; continue; }
        if (!w && c0 < left) { i += k; continue; }
        int vis = c0 < left ? col - left : w;
        if (used + vis > W) break;
        int attr = fgv[i] | bgv[i] << 8;
        if (attr != cur) { sgr(a, fgv[i], bgv[i]); cur = attr; }
        if (c0 < left || cp == '\t') { for (int j = 0; j < vis; j++) ab_add(a, " ", 1); }
        else if (cp == 0xFFFFFFFF) ab_add(a, "?", 1);
        else if (cp < 32 || cp == 127) {
            char t[2] = { '^', cp == 127 ? '?' : (char)(cp + 64) };
            if (fgv[i] != H_BAD) { sgr(a, H_BAD, bgv[i]); cur = -1; }
            ab_add(a, t, 2);
        } else ab_add(a, l->s + i, k);
        used += vis;
        i += k;
    }
    return used;
}

static int bracket_y[2], bracket_x[2], bracket_on;

static void find_bracket(Buf *b)
{
    bracket_on = 0;
    Line *l = &b->ln[b->cy];
    static const char *pairs = "()[]{}";
    int x = -1;
    const char *p = NULL;
    if (b->cx < l->len && (p = strchr(pairs, l->s[b->cx])) && *p) x = b->cx;
    else if (b->cx > 0 && (p = strchr(pairs, l->s[b->cx - 1])) && *p) x = b->cx - 1;
    if (x < 0) return;
    int idx = p - pairs, dir = idx % 2 ? -1 : 1;
    char me = pairs[idx], other = pairs[idx + dir];
    int depth = 0, y = b->cy, i = x, lim = 3000;
    while (lim-- > 0) {
        Line *t = &b->ln[y];
        for (; i >= 0 && i < t->len; i += dir) {
            if (t->s[i] == me) depth++;
            else if (t->s[i] == other && --depth == 0) {
                bracket_y[0] = b->cy; bracket_x[0] = x;
                bracket_y[1] = y; bracket_x[1] = i;
                bracket_on = 1;
                return;
            }
        }
        y += dir;
        if (y < 0 || y >= b->n) return;
        i = dir > 0 ? 0 : b->ln[y].len - 1;
    }
}

/* match bracket for Ctrl+] */
int bracket_target(Buf *b, int *y, int *x)
{
    find_bracket(b);
    if (!bracket_on) return 0;
    *y = bracket_y[1];
    *x = bracket_x[1];
    return 1;
}

static void sel_bounds(Buf *b, int *y1, int *x1, int *y2, int *x2)
{
    if (b->sy < b->cy || (b->sy == b->cy && b->sx < b->cx)) { *y1 = b->sy; *x1 = b->sx; *y2 = b->cy; *x2 = b->cx; }
    else { *y1 = b->cy; *x1 = b->cx; *y2 = b->sy; *x2 = b->sx; }
}

static void prep_line(Buf *b, int y)
{
    Line *l = &b->ln[y];
    if (l->len + 1 > fgcap) {
        fgcap = l->len + 256;
        fgv = xrealloc(fgv, fgcap);
        bgv = xrealloc(bgv, fgcap);
    }
    hl_line(b, y, y ? b->st[y - 1] : 0, fgv);
    memset(bgv, BG_NONE, l->len + 1);
    if (s_show && s_ok) {
        regmatch_t m[10];
        for (int from = 0; from <= l->len && s_match(l, from, m);) {
            memset(bgv + m[0].rm_so, BG_MATCH, m[0].rm_eo - m[0].rm_so);
            from = m[0].rm_eo;
        }
    }
    if (bracket_on)
        for (int i = 0; i < 2; i++)
            if (bracket_y[i] == y) bgv[bracket_x[i]] = BG_BRACKET;
    if (b->sel) {
        int y1, x1, y2, x2;
        sel_bounds(b, &y1, &x1, &y2, &x2);
        if (y >= y1 && y <= y2) {
            int a = y == y1 ? x1 : 0, e = y == y2 ? x2 : l->len;
            memset(bgv + a, BG_SEL, e - a);
            if (y < y2) bgv[l->len] = BG_SEL;
        }
    }
}

static const char *short_name(Buf *b)
{
    if (!b->path) return "untitled";
    const char *s = strrchr(b->path, '/');
    return s ? s + 1 : b->path;
}

static void draw_status(Abuf *a, int *pcx)
{
    int C = chrome_w(R - 1);
    Buf *b = CB;
    a->n = 0;
    if (P.active) {
        ab_str(a, P.bad ? "\033[0;1;38;5;203m" : "\033[0;1;38;5;214m");
        int lw = ab_trunc(a, P.label, P.len || P.fresh ? C - 12 : C - 2);
        ab_str(a, "\033[0m ");
        lw++;
        int avail = C - lw - 1;
        /* keep the cursor visible inside the prompt */
        int cw = 0, start = 0;
        {
            char t[512];
            memcpy(t, P.buf, P.cur);
            t[P.cur] = 0;
            cw = strwidth(t);
        }
        while (cw > avail && start < P.cur) {
            uint32_t cp;
            int k = u8_dec(P.buf + start, P.len - start, &cp);
            cw -= cwidth(cp);
            start += k;
        }
        if (P.fresh && P.len) ab_str(a, "\033[48;5;25m");
        ab_trunc(a, P.buf + start, avail);
        *pcx = lw + cw;
        return;
    }
    ab_str(a, "\033[0;38;5;252;48;5;237m ");
    int w = 1;
    char right[96];
    int rn;
    if (b->sel) {
        int y1, x1, y2, x2;
        sel_bounds(b, &y1, &x1, &y2, &x2);
        rn = y1 == y2 ? snprintf(right, sizeof right, "%s%d:%d [%d] ", b->sel == 2 ? "MARK " : "", b->cy + 1, vcol(&b->ln[b->cy], 0, b->cx) + 1, x2 - x1)
                      : snprintf(right, sizeof right, "%s%d:%d [%dL] ", b->sel == 2 ? "MARK " : "", b->cy + 1, vcol(&b->ln[b->cy], 0, b->cx) + 1, y2 - y1 + 1);
    } else
        rn = snprintf(right, sizeof right, "%d:%d %s ", b->cy + 1, vcol(&b->ln[b->cy], 0, b->cx) + 1, langs[b->lang].name);
    if (C < 40 && !b->sel) rn = snprintf(right, sizeof right, "%d:%d ", b->cy + 1, vcol(&b->ln[b->cy], 0, b->cx) + 1);
    int room = C - rn - 1;
    if (msg[0]) {
        ab_str(a, msg_err ? "\033[1;38;5;203m" : "\033[1;38;5;229m");
        w += ab_trunc(a, msg, room);
    } else {
        if (nb > 1) { char t[16]; snprintf(t, sizeof t, "%d/%d ", cb + 1, nb); ab_str(a, "\033[38;5;244m"); w += ab_trunc(a, t, room); }
        ab_str(a, "\033[1;38;5;255m");
        w += ab_trunc(a, short_name(b), room - w + 1);
        if (buf_dirty(b) && w < room) { ab_str(a, "\033[38;5;214m*"); w++; }
        ab_str(a, "\033[22;38;5;252m");
    }
    ab_str(a, "\033[22;38;5;250m");
    while (w < C - rn) { ab_add(a, " ", 1); w++; }
    ab_trunc(a, right, C - w);
}

void draw(void)
{
    Buf *b = CB;
    buf_wake(b);
    ui_layout();
    int H = text_h(), gw = gutter_w(b), W = text_w(b);
    scroll_fix(b);
    find_bracket(b);
    hl_states(b, b->top + H + 1);
    static Abuf row, st;
    int cy = -1, cx = 0;
    int ccnt = layout(b, b->cy, W), cr = cur_row(b->cx, ccnt), cfrom = rs[cr];
    int y = b->top, sub = b->topsub;
    scr_begin();
    if (ui_y0) { row.n = 0; menubar_row(&row); scr_row(0, &row); }
    if (ui_y0 > 1) { row.n = 0; tabs_row(&row); scr_row(1, &row); }
#define LEAD(r) do { row.n = 0; if (ui_x0) panel_row(&row, r, H); } while (0)
    for (int r = 0; r < H;) {
        LEAD(r);
        if (y >= b->n) {
            if (gw) { ab_str(&row, "\033[38;5;238m"); for (int i = 0; i < gw - 2; i++) ab_add(&row, " ", 1); ab_str(&row, "~"); }
            else ab_str(&row, "\033[38;5;238m~");
            scr_row(ui_y0 + r++, &row);
            continue;
        }
        Line *l = &b->ln[y];
        int cnt = layout(b, y, W);
        /* rs[] is reused below, so copy the row starts we need */
        int starts[65];
        int nst = cnt < 64 ? cnt : 64;
        memcpy(starts, rs, nst * sizeof(int));
        starts[nst] = cnt > nst ? rs[nst] : l->len;
        prep_line(b, y);
        for (; sub < cnt && r < H; sub++, r++) {
            LEAD(r);
            if (gw) {
                if (sub == 0) ab_fmt(&row, y == b->cy ? "\033[0;1;38;5;250m%*d " : "\033[0;38;5;240m%*d ", gw - 1, y + 1);
                else ab_fmt(&row, "%*s", gw, "");
            }
            int from, to;
            if (sub < nst) { from = starts[sub]; to = starts[sub + 1]; }
            else {      /* very long wrapped line: recompute the tail */
                layout(b, y, W);
                from = rs[sub]; to = sub + 1 < cnt ? rs[sub + 1] : l->len;
            }
            int used = render_seg(&row, l, from, to, b->wrap ? 0 : b->left, W);
            if (sub == cnt - 1 && bgv[l->len] == BG_SEL && used < W) { sgr(&row, H_NORM, BG_SEL); ab_add(&row, " ", 1); }
            if (y == b->cy && sub == cr) {
                cy = ui_y0 + r;
                cx = ui_x0 + gw + (b->wrap ? vcol(l, cfrom, b->cx) : vcol(l, 0, b->cx) - b->left);
                if (cx >= C) cx = C - 1;
            }
            scr_row(ui_y0 + r, &row);
        }
        y++;
        sub = 0;
    }
    int pcx = -1;
    draw_status(&st, &pcx);
    scr_row(R - 1, &st);
    if (panel_focused() || menu_active()) cy = -1;
    if (P.active) { cy = R - 1; cx = pcx < chrome_w(R - 1) ? pcx : chrome_w(R - 1) - 1; }
    menu_overlay();
    scr_end(cy, cx);
}

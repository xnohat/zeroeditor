/* Text buffer: lines, UTF-8, undo/redo, load/save */
#include "ze.h"
#include <fcntl.h>
#include <limits.h>

static unsigned next_id = 1, next_group = 1;

void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) { term_restore(); fputs("zedit: out of memory\n", stderr); exit(1); }
    return p;
}

char *xstrndup(const char *s, int n)
{
    char *p = xrealloc(NULL, n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

/* ---- UTF-8 ---- */
int u8_dec(const char *s, int n, uint32_t *cp)
{
    const unsigned char *u = (const unsigned char *)s;
    unsigned c = u[0];
    int k;
    if (c < 0x80) { *cp = c; return 1; }
    if (c >= 0xC2 && c < 0xE0) { k = 2; c &= 0x1F; }
    else if (c >= 0xE0 && c < 0xF0) { k = 3; c &= 0x0F; }
    else if (c >= 0xF0 && c < 0xF5) { k = 4; c &= 0x07; }
    else { *cp = 0xFFFFFFFF; return 1; }
    if (k > n) { *cp = 0xFFFFFFFF; return 1; }
    for (int i = 1; i < k; i++) {
        if ((u[i] & 0xC0) != 0x80) { *cp = 0xFFFFFFFF; return 1; }
        c = c << 6 | (u[i] & 0x3F);
    }
    if ((k == 3 && c < 0x800) || (k == 4 && (c < 0x10000 || c > 0x10FFFF))) { *cp = 0xFFFFFFFF; return 1; }
    *cp = c;
    return k;
}

int u8_enc(uint32_t c, char *o)
{
    if (c < 0x80) { o[0] = c; return 1; }
    if (c < 0x800) { o[0] = 0xC0 | c >> 6; o[1] = 0x80 | (c & 0x3F); return 2; }
    if (c < 0x10000) { o[0] = 0xE0 | c >> 12; o[1] = 0x80 | (c >> 6 & 0x3F); o[2] = 0x80 | (c & 0x3F); return 3; }
    o[0] = 0xF0 | c >> 18; o[1] = 0x80 | (c >> 12 & 0x3F); o[2] = 0x80 | (c >> 6 & 0x3F); o[3] = 0x80 | (c & 0x3F);
    return 4;
}

/* same width rules as zeroterm, so the cursor lands where the glyph is drawn */
static const uint16_t wide_sym[][2] = {
    {0x231A, 0x231B}, {0x2329, 0x232A}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0}, {0x23F3, 0x23F3},
    {0x25FD, 0x25FE}, {0x2614, 0x2615}, {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693},
    {0x26A1, 0x26A1}, {0x26AA, 0x26AB}, {0x26BD, 0x26BE}, {0x26C4, 0x26C5}, {0x26CE, 0x26CE},
    {0x26D4, 0x26D4}, {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5}, {0x26FA, 0x26FA},
    {0x26FD, 0x26FD}, {0x2705, 0x2705}, {0x270A, 0x270B}, {0x2728, 0x2728}, {0x274C, 0x274C},
    {0x274E, 0x274E}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0},
    {0x27BF, 0x27BF}, {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55},
};

int cwidth(uint32_t c)
{
    if (c == 0xFFFFFFFF) return 1;
    if (c < 32 || c == 127) return 2;                  /* drawn as ^X */
    if ((c >= 0x300 && c <= 0x36F) || (c >= 0x200B && c <= 0x200F) || (c >= 0xFE00 && c <= 0xFE0F) ||
        c == 0xFEFF || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x20D0 && c <= 0x20FF) ||
        (c >= 0xE0100 && c <= 0xE01EF)) return 0;
    if (c >= 0x231A && c <= 0x2B55)
        for (unsigned i = 0; i < sizeof wide_sym / sizeof wide_sym[0]; i++)
            if (c >= wide_sym[i][0] && c <= wide_sym[i][1]) return 2;
    if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
        (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE6F) || (c >= 0xFF00 && c <= 0xFF60) ||
        (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1FAFF) || (c >= 0x20000 && c <= 0x3FFFD))
        return 2;
    return 1;
}

int chw(uint32_t cp, int col)
{
    if (cp == '\t') return cfg.tabw - col % cfg.tabw;
    return cwidth(cp);
}

int strwidth(const char *s)
{
    int w = 0, n = strlen(s);
    for (int i = 0; i < n;) {
        uint32_t cp;
        i += u8_dec(s + i, n - i, &cp);
        w += chw(cp, w);
    }
    return w;
}

/* next/previous character; combining marks stay with their base */
int u8_next(const char *s, int len, int i)
{
    uint32_t cp;
    if (i >= len) return len;
    i += u8_dec(s + i, len - i, &cp);
    while (i < len) {
        int k = u8_dec(s + i, len - i, &cp);
        if (cp == 0xFFFFFFFF || cp < 32 || cwidth(cp)) break;
        i += k;
    }
    return i;
}

int u8_prev(const char *s, int i)
{
    if (i <= 0) return 0;
    for (;;) {
        int j = i - 1;
        while (j > 0 && ((unsigned char)s[j] & 0xC0) == 0x80 && i - j < 4) j--;
        uint32_t cp;
        int k = u8_dec(s + j, i - j, &cp);
        if (j + k != i) j = i - 1;                    /* stray continuation byte */
        else if (j > 0 && cp >= 32 && cp != 0xFFFFFFFF && cwidth(cp) == 0) { i = j; continue; }
        return j;
    }
}

/* ---- lines ---- */
static void line_reserve(Line *l, int n)
{
    if (n + 1 <= l->cap) return;
    int c = l->cap ? l->cap : 16;
    while (c < n + 1) c *= 2;
    l->s = xrealloc(l->s, c);
    l->cap = c;
}

void line_set(Line *l, const char *s, int n)
{
    line_reserve(l, n);
    memmove(l->s, s, n);
    l->len = n;
    l->s[n] = 0;
}

static void line_ins(Line *l, int x, const char *s, int n)
{
    line_reserve(l, l->len + n);
    memmove(l->s + x + n, l->s + x, l->len - x + 1);
    memcpy(l->s + x, s, n);
    l->len += n;
}

static void lines_open(Buf *b, int at, int k)
{
    if (b->n + k > b->cap) {
        int c = b->cap ? b->cap : 64;
        while (c < b->n + k) c *= 2;
        b->ln = xrealloc(b->ln, c * sizeof(Line));
        b->cap = c;
    }
    memmove(b->ln + at + k, b->ln + at, (b->n - at) * sizeof(Line));
    for (int i = 0; i < k; i++) {
        b->ln[at + i] = (Line){ 0 };
        line_set(&b->ln[at + i], "", 0);
    }
    b->n += k;
}

static void lines_close(Buf *b, int at, int k)
{
    for (int i = 0; i < k; i++) free(b->ln[at + i].s);
    memmove(b->ln + at, b->ln + at + k, (b->n - at - k) * sizeof(Line));
    b->n -= k;
}

Buf *buf_new(void)
{
    Buf *b = xrealloc(NULL, sizeof *b);
    memset(b, 0, sizeof *b);
    lines_open(b, 0, 1);
    b->eol = 1;
    b->want = -1;
    b->iw = 4;
    b->expand = 1;
    b->wrap = -1;
    return b;
}

static void us_free(UStack *u)
{
    for (int i = 0; i < u->n; i++) free(u->v[i].text);
    u->n = 0;
}

void buf_free(Buf *b)
{
    free(b->pack);
    if (b->ln) for (int i = 0; i < b->n; i++) free(b->ln[i].s);
    free(b->ln);
    us_free(&b->un); free(b->un.v);
    us_free(&b->re); free(b->re.v);
    free(b->st);
    free(b->path);
    free(b);
}

void buf_touch(Buf *b, int y)
{
    if (b->stvalid > y) b->stvalid = y;
}

/* ---- raw edits ---- */
static void end_pos(int y, int x, const char *s, int n, int *ey, int *ex)
{
    const char *nl = memrchr(s, '\n', n);
    if (!nl) { *ey = y; *ex = x + n; return; }
    int k = 0;
    for (int i = 0; i < n; i++) k += s[i] == '\n';
    *ey = y + k;
    *ex = s + n - nl - 1;
}

static void raw_insert(Buf *b, int y, int x, const char *s, int n)
{
    b->ver++;
    const char *nl = memchr(s, '\n', n);
    if (!nl) { line_ins(&b->ln[y], x, s, n); return; }
    int k = 0;
    for (int i = 0; i < n; i++) k += s[i] == '\n';
    lines_open(b, y + 1, k);
    Line *l = &b->ln[y], *last = &b->ln[y + k];
    const char *ls = memrchr(s, '\n', n) + 1;
    int lsn = s + n - ls;
    line_set(last, ls, lsn);
    line_ins(last, lsn, l->s + x, l->len - x);
    l->len = x;
    l->s[x] = 0;
    line_ins(l, x, s, nl - s);
    const char *p = nl + 1;
    for (int i = y + 1; i < y + k; i++) {
        const char *q = memchr(p, '\n', s + n - p);
        line_set(&b->ln[i], p, q - p);
        p = q + 1;
    }
}

char *buf_text(Buf *b, int y1, int x1, int y2, int x2, int *outn)
{
    buf_wake(b);
    int n;
    if (y1 == y2) n = x2 - x1;
    else {
        n = b->ln[y1].len - x1 + 1 + x2;
        for (int i = y1 + 1; i < y2; i++) n += b->ln[i].len + 1;
    }
    char *t = xrealloc(NULL, n + 1), *p = t;
    if (y1 == y2) { memcpy(p, b->ln[y1].s + x1, n); p += n; }
    else {
        memcpy(p, b->ln[y1].s + x1, b->ln[y1].len - x1); p += b->ln[y1].len - x1; *p++ = '\n';
        for (int i = y1 + 1; i < y2; i++) { memcpy(p, b->ln[i].s, b->ln[i].len); p += b->ln[i].len; *p++ = '\n'; }
        memcpy(p, b->ln[y2].s, x2); p += x2;
    }
    *p = 0;
    *outn = n;
    return t;
}

static char *raw_delete(Buf *b, int y1, int x1, int y2, int x2, int *outn)
{
    char *t = buf_text(b, y1, x1, y2, x2, outn);
    Line *a = &b->ln[y1];
    b->ver++;
    if (y1 == y2) {
        memmove(a->s + x1, a->s + x2, a->len - x2 + 1);
        a->len -= x2 - x1;
    } else {
        a->len = x1;
        a->s[x1] = 0;
        line_ins(a, x1, b->ln[y2].s + x2, b->ln[y2].len - x2);
        lines_close(b, y1 + 1, y2 - y1);
    }
    return t;
}

/* ---- recorded edits ---- */
static void push(UStack *u, Undo d)
{
    if (u->n == u->cap) {
        u->cap = u->cap ? u->cap * 2 : 64;
        u->v = xrealloc(u->v, u->cap * sizeof(Undo));
    }
    u->v[u->n++] = d;
}

static void trim_undo(Buf *b)
{
    if (b->un.n < 20000) return;
    int k = 5000;
    while (k < b->un.n && b->un.v[k].group == b->un.v[k - 1].group) k++;
    for (int i = 0; i < k; i++) free(b->un.v[i].text);
    memmove(b->un.v, b->un.v + k, (b->un.n - k) * sizeof(Undo));
    b->un.n -= k;
}

void buf_begin(Buf *b, int kind)
{
    if (!kind || kind != b->lastkind) b->group = next_group++;
    b->lastkind = kind;
}

void buf_insert(Buf *b, int y, int x, const char *s, int n, int *ey, int *ex)
{
    buf_wake(b);
    int dy, dx;
    end_pos(y, x, s, n, &dy, &dx);
    if (ey) *ey = dy;
    if (ex) *ex = dx;
    if (!n) return;
    raw_insert(b, y, x, s, n);
    buf_touch(b, y);
    us_free(&b->re);
    Undo *t = b->un.n ? &b->un.v[b->un.n - 1] : NULL;
    if (t && t->type == 'i' && t->group == b->group && t->y == y && t->x + t->len == x &&
        !memchr(s, '\n', n) && !memchr(t->text, '\n', t->len)) {
        t->text = xrealloc(t->text, t->len + n + 1);
        memcpy(t->text + t->len, s, n);
        t->len += n;
        t->text[t->len] = 0;
        t->id = next_id++;
        return;
    }
    push(&b->un, (Undo){ 'i', y, x, n, xstrndup(s, n), b->group, next_id++, b->cy, b->cx });
    trim_undo(b);
}

char *buf_delete(Buf *b, int y1, int x1, int y2, int x2, int *outn)
{
    buf_wake(b);
    int n;
    char *t = raw_delete(b, y1, x1, y2, x2, &n);
    if (outn) *outn = n;
    if (!n) return t;
    buf_touch(b, y1);
    us_free(&b->re);
    Undo *u = b->un.n ? &b->un.v[b->un.n - 1] : NULL;
    if (u && u->type == 'd' && u->group == b->group && y1 == y2 && u->y == y1 && !memchr(u->text, '\n', u->len)) {
        if (x2 == u->x) {                       /* backspace: prepend */
            char *nt = xrealloc(NULL, u->len + n + 1);
            memcpy(nt, t, n);
            memcpy(nt + n, u->text, u->len + 1);
            free(u->text);
            u->text = nt; u->len += n; u->x = x1; u->id = next_id++;
            return t;
        }
        if (x1 == u->x) {                       /* delete key: append */
            u->text = xrealloc(u->text, u->len + n + 1);
            memcpy(u->text + u->len, t, n + 1);
            u->len += n; u->id = next_id++;
            return t;
        }
    }
    push(&b->un, (Undo){ 'd', y1, x1, n, xstrndup(t, n), b->group, next_id++, b->cy, b->cx });
    trim_undo(b);
    return t;
}

static void clamp(Buf *b)
{
    if (b->cy >= b->n) b->cy = b->n - 1;
    if (b->cy < 0) b->cy = 0;
    if (b->cx > b->ln[b->cy].len) b->cx = b->ln[b->cy].len;
    if (b->cx < 0) b->cx = 0;
}

/* can d be applied here? present: d's text must already be at (y,x). Guards history restored from a session. */
static int fits(Buf *b, Undo *d, int present)
{
    if (d->y < 0 || d->y >= b->n || d->x < 0 || d->x > b->ln[d->y].len || d->len < 0) return 0;
    if (!present) return 1;
    int ey, ex, n;
    end_pos(d->y, d->x, d->text, d->len, &ey, &ex);
    if (ey >= b->n || ex > b->ln[ey].len) return 0;
    char *t = buf_text(b, d->y, d->x, ey, ex, &n);
    int ok = n == d->len && !memcmp(t, d->text, n);
    free(t);
    return ok;
}

static int history_broken(Buf *b)
{
    us_free(&b->un);
    us_free(&b->re);
    b->saved_id = ~0u;
    set_msg(1, "Undo history does not match the text; cleared");
    return 0;
}

int buf_undo(Buf *b)
{
    buf_wake(b);
    if (!b->un.n) return 0;
    unsigned g = b->un.v[b->un.n - 1].group;
    while (b->un.n && b->un.v[b->un.n - 1].group == g) {
        if (!fits(b, &b->un.v[b->un.n - 1], b->un.v[b->un.n - 1].type == 'i')) return history_broken(b);
        Undo d = b->un.v[--b->un.n];
        int ey, ex, k;
        if (d.type == 'i') {
            end_pos(d.y, d.x, d.text, d.len, &ey, &ex);
            free(raw_delete(b, d.y, d.x, ey, ex, &k));
        } else raw_insert(b, d.y, d.x, d.text, d.len);
        buf_touch(b, d.y);
        b->cy = d.cy; b->cx = d.cx;
        push(&b->re, d);
    }
    b->group = next_group++;
    b->lastkind = 0;
    clamp(b);
    return 1;
}

int buf_redo(Buf *b)
{
    buf_wake(b);
    if (!b->re.n) return 0;
    unsigned g = b->re.v[b->re.n - 1].group;
    while (b->re.n && b->re.v[b->re.n - 1].group == g) {
        if (!fits(b, &b->re.v[b->re.n - 1], b->re.v[b->re.n - 1].type == 'd')) return history_broken(b);
        Undo d = b->re.v[--b->re.n];
        int ey, ex, k;
        end_pos(d.y, d.x, d.text, d.len, &ey, &ex);
        if (d.type == 'i') { raw_insert(b, d.y, d.x, d.text, d.len); b->cy = ey; b->cx = ex; }
        else { free(raw_delete(b, d.y, d.x, ey, ex, &k)); b->cy = d.y; b->cx = d.x; }
        buf_touch(b, d.y);
        push(&b->un, d);
    }
    b->group = next_group++;
    b->lastkind = 0;
    clamp(b);
    return 1;
}

static unsigned state_id(Buf *b) { return b->un.n ? b->un.v[b->un.n - 1].id : 0; }
int buf_dirty(Buf *b) { return state_id(b) != b->saved_id; }
void buf_mark_saved(Buf *b) { b->saved_id = state_id(b); }

/* ids from a restored history must not be handed out again */
void buf_ids_seen(unsigned id, unsigned group)
{
    if (id != ~0u && id >= next_id) next_id = id + 1;
    if (group >= next_group) next_group = group + 1;
}

/* replace the whole text; lines are split on '\n' exactly (no CRLF or final-newline guessing) */
void buf_set_text(Buf *b, const char *d, size_t n)
{
    buf_wake(b);
    int lines = 1;
    for (size_t i = 0; i < n; i++) lines += d[i] == '\n';
    for (int i = 0; i < b->n; i++) free(b->ln[i].s);
    b->n = 0;
    lines_open(b, 0, lines);
    size_t p = 0;
    for (int i = 0; i < lines; i++) {
        const char *e = p < n ? memchr(d + p, '\n', n - p) : NULL;
        size_t len = e ? (size_t)(e - d) - p : n - p;
        line_set(&b->ln[i], d + p, len);
        p += len + 1;
    }
    b->stvalid = 0;
    b->ver++;
}

/* A tab that is not on screen keeps its text as one block: about the file size, instead of
   a malloc'd line each (header + rounding + the line array: ~2.5x the file). Undo stays as is. */
void buf_sleep(Buf *b)
{
    if (b->pack || !b->ln) return;
    size_t n = 0, o = 0;
    for (int i = 0; i < b->n; i++) n += b->ln[i].len + 1;
    char *p = malloc(n);
    if (!p) return;
    for (int i = 0; i < b->n; i++) {
        memcpy(p + o, b->ln[i].s, b->ln[i].len);
        o += b->ln[i].len;
        p[o++] = '\n';
        free(b->ln[i].s);
    }
    free(b->ln);
    b->ln = NULL;
    b->cap = 0;
    b->pack = p;
    b->packn = n - 1;
    free(b->st);
    b->st = NULL;
    b->stcap = 0;
    b->stvalid = 0;
}

void buf_wake(Buf *b)
{
    if (!b->pack) return;
    char *d = b->pack;
    size_t n = b->packn, p = 0;
    int lines = b->n;
    b->pack = NULL;
    b->n = 0;
    lines_open(b, 0, lines);
    for (int i = 0; i < lines; i++) {
        const char *e = p < n ? memchr(d + p, '\n', n - p) : NULL;
        size_t len = e ? (size_t)(e - d) - p : n - p;
        line_set(&b->ln[i], d + p, len);
        p += len + 1;
    }
    free(d);
}

/* ---- files ---- */
int buf_load(Buf *b, const char *path)
{
    buf_wake(b);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return errno == ENOENT ? 1 : -1;
    struct stat st;
    if (fstat(fd, &st) < 0) { close(fd); return -1; }
    if (S_ISDIR(st.st_mode)) { close(fd); errno = EISDIR; return -1; }
    size_t cap = st.st_size > 0 ? st.st_size + 1 : 4096, n = 0;
    char *d = xrealloc(NULL, cap);
    for (;;) {
        if (n == cap) d = xrealloc(d, cap *= 2);
        ssize_t r = read(fd, d + n, cap - n);
        if (r < 0) { if (errno == EINTR) continue; int e = errno; free(d); close(fd); errno = e; return -1; }
        if (!r) break;
        n += r;
    }
    close(fd);
    b->mtime = st.st_mtim;
    b->have_mtime = 1;

    char *nl = memchr(d, '\n', n);
    b->crlf = nl && nl > d && nl[-1] == '\r';
    b->eol = n == 0 || d[n - 1] == '\n';
    int lines = 1;
    for (size_t i = 0; i < n; i++) lines += d[i] == '\n';
    if (b->eol) lines--;
    if (lines < 1) lines = 1;
    for (int i = 0; i < b->n; i++) free(b->ln[i].s);
    b->n = 0;
    lines_open(b, 0, lines);
    size_t p = 0;
    for (int i = 0; i < lines; i++) {
        char *e = p < n ? memchr(d + p, '\n', n - p) : NULL;
        size_t len = e ? (size_t)(e - d) - p : n - p;
        size_t sl = len;
        if (b->crlf && sl && d[p + sl - 1] == '\r') sl--;
        line_set(&b->ln[i], d + p, sl);
        p += len + 1;
    }
    free(d);
    b->stvalid = 0;
    b->ver++;
    return 0;
}

int buf_write_fd(Buf *b, int fd)
{
    buf_wake(b);
    size_t cap = 1 << 16, n = 0;
    char *o = xrealloc(NULL, cap);
    for (int i = 0; i < b->n; i++) {
        Line *l = &b->ln[i];
        size_t need = l->len + 2;
        if (n + need > cap) {
            if (n) { if (write(fd, o, n) != (ssize_t)n) { free(o); return errno ? errno : EIO; } n = 0; }
            if (need > cap) o = xrealloc(o, cap = need);
        }
        memcpy(o + n, l->s, l->len);
        n += l->len;
        if (i < b->n - 1 || b->eol) {
            if (b->crlf) o[n++] = '\r';
            o[n++] = '\n';
        }
    }
    if (n && write(fd, o, n) != (ssize_t)n) { free(o); return errno ? errno : EIO; }
    free(o);
    return 0;
}

/* write to a temp file next to the target, then rename over it */
int buf_write(Buf *b, const char *path)
{
    char real[PATH_MAX], tmp[PATH_MAX + 16];
    if (realpath(path, real)) path = real;
    struct stat st;
    int exists = stat(path, &st) == 0;
    int fd = -1;
    if (!exists || st.st_nlink == 1) {
        snprintf(tmp, sizeof tmp, "%s.zeXXXXXX", path);
        fd = mkstemp(tmp);
    }
    if (fd < 0) {                      /* directory not writable (or hard links): write in place */
        fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd < 0) return errno;
        int e = buf_write_fd(b, fd);
        if (close(fd) < 0 && !e) e = errno;
        return e;
    }
    if (exists) {
        fchmod(fd, st.st_mode & 07777);
        if (fchown(fd, st.st_uid, st.st_gid)) {}
    } else {
        mode_t m = umask(0);
        umask(m);
        fchmod(fd, 0666 & ~m);
    }
    int e = buf_write_fd(b, fd);
    if (!e && fsync(fd) < 0) e = errno;
    if (close(fd) < 0 && !e) e = errno;
    if (!e && rename(tmp, path) < 0) e = errno;
    if (e) unlink(tmp);
    return e;
}

/* tabs or spaces, and how wide one indent level is */
void buf_guess_indent(Buf *b)
{
    int tabs = 0, spaces = 0, w[9] = { 0 }, prev = 0;
    for (int i = 0; i < b->n && i < 2000; i++) {
        Line *l = &b->ln[i];
        if (!l->len) continue;
        if (l->s[0] == '\t') { tabs++; continue; }
        int k = 0;
        while (k < l->len && l->s[k] == ' ') k++;
        if (k == l->len) continue;
        if (k) spaces++;
        int d = k > prev ? k - prev : 0;
        if (d >= 2 && d <= 8) w[d]++;
        prev = k;
    }
    if (tabs > spaces) { b->expand = 0; b->iw = cfg.tabw; return; }
    if (spaces) {
        int best = 0;
        for (int i = 2; i <= 8; i++) if (w[i] > w[best]) best = i;
        if (best) b->iw = best;
    }
}

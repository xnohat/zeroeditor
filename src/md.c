/* Markdown preview (F4): renders the buffer as styled, wrapped text in a read-only view */
#include "ze.h"
#include <ctype.h>

/* ---- styled text ---- */
enum { S_B = 1, S_I = 2, S_U = 4, S_X = 8, S_CODE = 16, S_LINK = 32, S_DIM = 64 };
#define S_COL(c) ((c) << 8)
enum { CL_NONE, CL_H1, CL_H2, CL_H3, CL_QUOTE, CL_OK, CL_BULLET, CL_RULE, CL_H4, CL_NOTE, CL_WARN };
static const short colfg[] = { -1, 214, 117, 180, 109, 114, 214, 240, 223, 75, 203 };

typedef struct { char *s; unsigned short *st; int n, cap; } Rich;

static void r_add(Rich *r, const char *s, int n, unsigned st)
{
    if (r->n + n + 1 > r->cap) {
        while (r->n + n + 1 > r->cap) r->cap = r->cap ? r->cap * 2 : 128;
        r->s = xrealloc(r->s, r->cap);
        r->st = xrealloc(r->st, r->cap * sizeof *r->st);
    }
    memcpy(r->s + r->n, s, n);
    for (int i = 0; i < n; i++) r->st[r->n + i] = st;
    r->n += n;
    r->s[r->n] = 0;
}
static void r_str(Rich *r, const char *s, unsigned st) { r_add(r, s, strlen(s), st); }
static void r_cat(Rich *r, Rich *o) { for (int i = 0; i < o->n; i++) r_add(r, o->s + i, 1, o->st[i]); }
static void r_free(Rich *r) { free(r->s); free(r->st); *r = (Rich){ 0 }; }

static int r_width(Rich *r, int a, int b)
{
    int w = 0;
    for (int i = a; i < b;) {
        uint32_t cp;
        i += u8_dec(r->s + i, b - i, &cp);
        w += cp == '\t' || cp == '\n' ? 1 : cwidth(cp);
    }
    return w;
}

static void style(Abuf *a, unsigned st, int bg)
{
    int fg = colfg[(st >> 8) & 15];
    ab_str(a, "\033[0");
    if (st & S_B) ab_str(a, ";1");
    if (st & S_I) ab_str(a, ";3");
    if (st & (S_U | S_LINK)) ab_str(a, ";4");
    if (st & S_X) ab_str(a, ";9");
    if (fg < 0) fg = st & S_LINK ? 75 : st & S_CODE ? 150 : st & S_DIM ? 244 : -1;
    if (fg >= 0) ab_fmt(a, ";38;5;%d", fg);
    if (st & S_CODE && bg < 0) bg = 236;
    if (bg >= 0) ab_fmt(a, ";48;5;%d", bg);
    ab_str(a, "m");
}

/* append r[a,b) to an output row; returns cells used */
static int put(Abuf *o, Rich *r, int a, int b, unsigned extra)
{
    int w = 0, cur = -1;
    for (int i = a; i < b;) {
        uint32_t cp;
        int k = u8_dec(r->s + i, b - i, &cp);
        unsigned st = r->st[i] | extra;
        if ((int)st != cur) { style(o, st, -1); cur = st; }
        if (cp == '\t' || cp == '\n') { ab_add(o, " ", 1); w++; }
        else if (cp < 32 || cp == 0xFFFFFFFF) { ab_add(o, "?", 1); w++; }
        else { ab_add(o, r->s + i, k); w += cwidth(cp); }
        i += k;
    }
    return w;
}

/* soft wrap r into lines of at most W cells; '\n' forces a break. returns count, fills se[] pairs */
static int wrap(Rich *r, int W, int **se)
{
    int n = 0, cap = 16;
    *se = xrealloc(*se, cap * 2 * sizeof(int));
    int start = 0, col = 0, sp = -1;
    if (W < 1) W = 1;
    for (int i = 0; i <= r->n;) {
        if (i == r->n || r->s[i] == '\n') {
            if (n == cap) *se = xrealloc(*se, (cap *= 2) * 2 * sizeof(int));
            (*se)[2 * n] = start; (*se)[2 * n + 1] = i; n++;
            if (i == r->n) break;
            start = ++i; col = 0; sp = -1;
            continue;
        }
        uint32_t cp;
        int k = u8_dec(r->s + i, r->n - i, &cp);
        int w = cp == '\t' ? 1 : cwidth(cp);
        if (col + w > W && col > 0) {
            int end = sp > start ? sp : i;
            if (n == cap) *se = xrealloc(*se, (cap *= 2) * 2 * sizeof(int));
            (*se)[2 * n] = start; (*se)[2 * n + 1] = end; n++;
            start = end;
            while (start < r->n && r->s[start] == ' ') start++;
            i = start; col = 0; sp = -1;
            continue;
        }
        if (cp == ' ') sp = i;
        col += w;
        i += k;
    }
    return n;
}

/* ---- inline markdown ---- */
static int is_punct(int c) { return c > 32 && c < 127 && !isalnum(c); }

static const char *find_str(const char *s, int n, int from, const char *t)
{
    int tl = strlen(t);
    for (int i = from; i + tl <= n; i++) if (!memcmp(s + i, t, tl)) return s + i;
    return NULL;
}

static void inl(Rich *o, const char *s, int n, unsigned st);

/* closing delimiter of k chars c, at or after j */
static int close_delim(const char *s, int n, int j, char c, int k)
{
    for (; j + k <= n; j++) {
        if (s[j] == '`') {                       /* skip code spans */
            const char *e = memchr(s + j + 1, '`', n - j - 1);
            if (e) { j = e - s; continue; }
        }
        if (s[j] == '\\') { j++; continue; }
        int run = 0;
        while (j + run < n && s[j + run] == c) run++;
        if (run >= k && s[j - 1] != ' ' && s[j - 1] != '\t') {
            if (c == '_' && j + run < n && isalnum((unsigned char)s[j + run])) { j += run - 1; continue; }
            return j + run - k;
        }
        if (run) j += run - 1;
    }
    return -1;
}

static int match_bracket(const char *s, int n, int i, char open, char close)
{
    int d = 0;
    for (; i < n; i++) {
        if (s[i] == '\\') { i++; continue; }
        if (s[i] == open) d++;
        else if (s[i] == close && --d == 0) return i;
    }
    return -1;
}

static const struct { const char *e, *v; } ents[] = {
    { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&#39;", "'" }, { "&apos;", "'" },
    { "&nbsp;", " " }, { "&copy;", "\xc2\xa9" }, { "&reg;", "\xc2\xae" }, { "&mdash;", "\xe2\x80\x94" },
    { "&ndash;", "\xe2\x80\x93" }, { "&hellip;", "\xe2\x80\xa6" }, { "&rarr;", "\xe2\x86\x92" }, { "&larr;", "\xe2\x86\x90" },
};

static void inl(Rich *o, const char *s, int n, unsigned st)
{
    for (int i = 0; i < n;) {
        char c = s[i];
        if (c == '\\' && i + 1 < n && is_punct((unsigned char)s[i + 1])) { r_add(o, s + i + 1, 1, st); i += 2; continue; }
        if (c == '`') {
            int k = 0;
            while (i + k < n && s[i + k] == '`') k++;
            const char *e = s + i + k;
            for (;;) {
                e = find_str(s, n, e - s, k == 1 ? "`" : k == 2 ? "``" : "```");
                if (!e || e + k >= s + n || e[k] != '`') break;
                while (e < s + n && *e == '`') e++;
            }
            if (e) {
                int a = i + k, b = e - s;
                if (b - a >= 2 && s[a] == ' ' && s[b - 1] == ' ') a++, b--;
                r_add(o, s + a, b - a, (st & ~(S_I | S_B)) | S_CODE);
                i = e - s + k;
                continue;
            }
            r_add(o, s + i, k, st);
            i += k;
            continue;
        }
        if ((c == '*' || c == '_') ) {
            int k = 0;
            while (i + k < n && s[i + k] == c) k++;
            int intraword = c == '_' && i > 0 && isalnum((unsigned char)s[i - 1]);
            if (k <= 3 && !intraword && i + k < n && s[i + k] != ' ') {
                int e = close_delim(s, n, i + k + 1 > n ? n : i + k + 1, c, k);
                if (e < 0 && k > 1) e = -1;
                if (e > i + k - 1 && e >= i + k) {
                    unsigned add = k == 1 ? S_I : k == 2 ? S_B : S_B | S_I;
                    inl(o, s + i + k, e - i - k, st | add);
                    i = e + k;
                    continue;
                }
            }
            r_add(o, s + i, k, st);
            i += k;
            continue;
        }
        if (c == '~' && i + 1 < n && s[i + 1] == '~') {
            const char *e = find_str(s, n, i + 2, "~~");
            if (e && e > s + i + 2) { inl(o, s + i + 2, e - s - i - 2, st | S_X); i = e - s + 2; continue; }
        }
        if (c == '!' && i + 1 < n && s[i + 1] == '[') {
            int e = match_bracket(s, n, i + 1, '[', ']');
            if (e > 0 && e + 1 < n && s[e + 1] == '(') {
                int p = match_bracket(s, n, e + 1, '(', ')');
                if (p > 0) {
                    r_str(o, "[img", S_DIM);
                    if (e > i + 2) { r_str(o, ": ", S_DIM); inl(o, s + i + 2, e - i - 2, (st | S_I | S_DIM)); }
                    r_str(o, "]", S_DIM);
                    i = p + 1;
                    continue;
                }
            }
        }
        if (c == '[') {
            int e = match_bracket(s, n, i, '[', ']');
            if (e > 0) {
                if (s[i + 1] == '^') {                         /* footnote */
                    r_str(o, "[", S_DIM); r_add(o, s + i + 2, e - i - 2, S_DIM | S_COL(CL_NOTE)); r_str(o, "]", S_DIM);
                    i = e + 1;
                    continue;
                }
                if (e + 1 < n && s[e + 1] == '(') {
                    int p = match_bracket(s, n, e + 1, '(', ')');
                    if (p > 0) { inl(o, s + i + 1, e - i - 1, st | S_LINK); i = p + 1; continue; }
                }
                if (e + 1 < n && s[e + 1] == '[') {
                    int p = match_bracket(s, n, e + 1, '[', ']');
                    if (p > 0) { inl(o, s + i + 1, e - i - 1, st | S_LINK); i = p + 1; continue; }
                }
            }
        }
        if (c == '<') {
            if (i + 4 <= n && !memcmp(s + i, "<!--", 4)) {
                const char *e = find_str(s, n, i + 4, "-->");
                i = e ? e - s + 3 : n;
                continue;
            }
            const char *gt = memchr(s + i, '>', n - i);
            if (gt) {
                int len = gt - s - i - 1;
                const char *in = s + i + 1;
                if (len > 0 && !memchr(in, ' ', len) && (memchr(in, ':', len) || memchr(in, '@', len)) && in[0] != '/') {
                    r_add(o, in, len, st | S_LINK);
                    i = gt - s + 1;
                    continue;
                }
                if (len > 0 && (isalpha((unsigned char)in[0]) || in[0] == '/')) {
                    if (!strncasecmp(in, "br", 2) && (len == 2 || in[2] == '/' || in[2] == ' ')) r_add(o, "\n", 1, st);
                    i = gt - s + 1;                            /* drop other tags, keep their text */
                    continue;
                }
            }
        }
        if (c == '&') {
            int done = 0;
            for (unsigned j = 0; j < sizeof ents / sizeof ents[0]; j++) {
                int l = strlen(ents[j].e);
                if (i + l <= n && !memcmp(s + i, ents[j].e, l)) { r_str(o, ents[j].v, st); i += l; done = 1; break; }
            }
            if (done) continue;
        }
        if ((c == 'h' && (i + 8 <= n && (!memcmp(s + i, "https://", 8) || !memcmp(s + i, "http://", 7)))) &&
            (i == 0 || !isalnum((unsigned char)s[i - 1])) && !(st & S_LINK)) {
            int e = i;
            while (e < n && s[e] != ' ' && s[e] != '\n' && s[e] != '<') e++;
            while (e > i && strchr(".,;:!?)'\"", s[e - 1])) e--;
            r_add(o, s + i, e - i, st | S_LINK);
            i = e;
            continue;
        }
        int k = 1;
        while (i + k < n && ((unsigned char)s[i + k] & 0xC0) == 0x80) k++;
        r_add(o, s + i, k, st);
        i += k;
    }
}

/* ---- rendered rows ---- */
typedef struct { char *s; int src; } Row;
static Row *rows;
static int nrows, rcap;
static int *se;

static void emit(Abuf *a, int src)
{
    if (nrows == rcap) rows = xrealloc(rows, (rcap = rcap ? rcap * 2 : 256) * sizeof(Row));
    rows[nrows++] = (Row){ xstrdup(a->s ? a->s : ""), src };
    a->n = 0;
    if (a->s) a->s[0] = 0;
}

typedef struct { Rich p1, p2; int used; } Ctx;    /* prefix of the first row / of the rest */

static Rich *pre(Ctx *c) { Rich *p = c->used ? &c->p2 : &c->p1; c->used = 1; return p; }
static int pre_w(Ctx *c) { return r_width(&c->p2, 0, c->p2.n); }

static void emit_text(Ctx *c, Rich *t, int W, int src, unsigned extra)
{
    static Abuf a;
    int pw = pre_w(c), n = wrap(t, W - pw, &se);
    for (int i = 0; i < n; i++) {
        Rich *p = pre(c);
        put(&a, p, 0, p->n, 0);
        int a0 = se[2 * i], b0 = se[2 * i + 1];
        if (t->n) put(&a, t, a0, b0, extra);
        emit(&a, src);
    }
}

static void emit_blank(Ctx *c, int src)
{
    static Abuf a;
    Rich *p = &c->p2;
    int e = p->n;
    while (e > 0 && p->s[e - 1] == ' ') e--;
    put(&a, p, 0, e, 0);
    emit(&a, src);
}

static void emit_rule(Ctx *c, int W, const char *ch, unsigned st, int src)
{
    static Abuf a;
    Rich *p = pre(c);
    put(&a, p, 0, p->n, 0);
    style(&a, st, -1);
    for (int i = pre_w(c); i < W; i++) ab_str(&a, ch);
    emit(&a, src);
}

/* ---- blocks ---- */
typedef struct { const char *s; int n, src; } L;

static int indent(const L *l) { int i = 0; while (i < l->n && l->s[i] == ' ') i++; return i; }
static int blank(const L *l) { for (int i = 0; i < l->n; i++) if (l->s[i] != ' ' && l->s[i] != '\t') return 0; return 1; }

static int fence(const L *l, char *ch, int *len)
{
    int i = indent(l);
    if (i > 3 || i >= l->n || (l->s[i] != '`' && l->s[i] != '~')) return 0;
    int k = 0;
    while (i + k < l->n && l->s[i + k] == l->s[i]) k++;
    if (k < 3) return 0;
    if (l->s[i] == '`' && memchr(l->s + i + k, '`', l->n - i - k)) return 0;
    *ch = l->s[i]; *len = k;
    return 1;
}

static int heading(const L *l)
{
    int i = indent(l), k = 0;
    if (i > 3) return 0;
    while (i + k < l->n && l->s[i + k] == '#') k++;
    if (k < 1 || k > 6 || (i + k < l->n && l->s[i + k] != ' ' && l->s[i + k] != '\t')) return 0;
    return k;
}

static int hrule(const L *l)
{
    int i = indent(l), cnt = 0;
    if (i > 3 || i >= l->n) return 0;
    char c = l->s[i];
    if (c != '-' && c != '*' && c != '_') return 0;
    for (; i < l->n; i++) { if (l->s[i] == c) cnt++; else if (l->s[i] != ' ' && l->s[i] != '\t') return 0; }
    return cnt >= 3;
}

/* list marker: returns content offset, sets *ord (-1 bullet) */
static int list_item(const L *l, int *ord, int *ind)
{
    int i = indent(l);
    *ind = i;
    if (i >= l->n) return 0;
    int j = i;
    if (strchr("-*+", l->s[i])) { j = i + 1; *ord = -1; }
    else {
        while (j < l->n && j - i < 9 && isdigit((unsigned char)l->s[j])) j++;
        if (j == i || j >= l->n || (l->s[j] != '.' && l->s[j] != ')')) return 0;
        *ord = atoi(l->s + i);
        j++;
    }
    if (j < l->n && l->s[j] != ' ' && l->s[j] != '\t') return 0;
    int sp = 0;
    while (j + sp < l->n && l->s[j + sp] == ' ') sp++;
    if (j + sp >= l->n) return j + 1 > l->n ? l->n : j + (sp ? 1 : 0);
    if (sp > 4) sp = 1;
    return j + sp;
}

static int quote(const L *l) { int i = indent(l); return i <= 3 && i < l->n && l->s[i] == '>'; }

static int table_sep(const L *l)
{
    int bar = 0, dash = 0;
    for (int i = 0; i < l->n; i++) {
        char c = l->s[i];
        if (c == '|') bar++;
        else if (c == '-') dash++;
        else if (c != ':' && c != ' ' && c != '\t') return 0;
    }
    return dash && (bar || l->n >= 3);
}

static int cells(const L *l, const char **cs, int *cn, int max)
{
    int i = indent(l), e = l->n, n = 0;
    while (e > i && (l->s[e - 1] == ' ' || l->s[e - 1] == '\t')) e--;
    if (i < e && l->s[i] == '|') i++;
    if (e > i && l->s[e - 1] == '|' && (e < 2 || l->s[e - 2] != '\\')) e--;
    int start = i, code = 0;
    for (int j = i; j <= e; j++) {
        if (j < e && l->s[j] == '\\') { j++; continue; }
        if (j < e && l->s[j] == '`') code = !code;
        if (j == e || (l->s[j] == '|' && !code)) {
            int a = start, b = j;
            while (a < b && l->s[a] == ' ') a++;
            while (b > a && l->s[b - 1] == ' ') b--;
            if (n < max) { cs[n] = l->s + a; cn[n] = b - a; n++; }
            start = j + 1;
        }
    }
    return n;
}

static int starts_block(const L *l)
{
    char ch; int fl, ord, ind;
    return heading(l) || fence(l, &ch, &fl) || hrule(l) || quote(l) || (list_item(l, &ord, &ind) && !blank(l));
}

static void blocks(L *ls, int n, Ctx *c, int W, int depth);

static void child(L *ls, int n, Ctx *c, Rich *p1, Rich *p2, int W, int depth)
{
    Ctx k = { 0 };
    if (!c->used) r_cat(&k.p1, &c->p1); else r_cat(&k.p1, &c->p2);
    r_cat(&k.p1, p1);
    r_cat(&k.p2, &c->p2);
    r_cat(&k.p2, p2);
    blocks(ls, n, &k, W, depth);
    if (k.used) c->used = 1;
    r_free(&k.p1); r_free(&k.p2);
}

static const struct { const char *name, *ext; } fence_langs[] = {
    { "c", "c" }, { "h", "h" }, { "cpp", "cpp" }, { "c++", "cpp" }, { "python", "py" }, { "py", "py" },
    { "javascript", "js" }, { "js", "js" }, { "typescript", "ts" }, { "ts", "ts" }, { "jsx", "jsx" }, { "tsx", "tsx" },
    { "sh", "sh" }, { "bash", "sh" }, { "shell", "sh" }, { "console", "sh" }, { "zsh", "sh" }, { "go", "go" },
    { "rust", "rs" }, { "rs", "rs" }, { "java", "java" }, { "kotlin", "kt" }, { "lua", "lua" }, { "css", "css" },
    { "json", "json" }, { "make", "mk" }, { "makefile", "mk" }, { "diff", "diff" }, { "patch", "diff" },
    { "yaml", "yaml" }, { "yml", "yaml" }, { "toml", "toml" }, { "ini", "ini" }, { "html", "html" }, { "xml", "xml" },
    { "markdown", "md" }, { "md", "md" },
};

static void code_block(L *ls, int n, const char *info, int infol, Ctx *c, int W)
{
    Abuf t = { 0 };
    for (int i = 0; i < n; i++) { ab_add(&t, ls[i].s, ls[i].n); if (i < n - 1) ab_add(&t, "\n", 1); }
    Buf *b = buf_new();
    buf_set_text(b, t.s ? t.s : "", t.n);
    free(t.s);
    char name[64] = "", path[80] = "";
    int k = 0;
    while (k < infol && k < 63 && info[k] != ' ' && info[k] != '{') { name[k] = tolower((unsigned char)info[k]); k++; }
    name[k] = 0;
    for (unsigned i = 0; i < sizeof fence_langs / sizeof fence_langs[0]; i++)
        if (!strcmp(name, fence_langs[i].name)) snprintf(path, sizeof path, "x.%s", fence_langs[i].ext);
    b->lang = path[0] ? lang_detect(path, b->ln[0].s) : 0;
    hl_states(b, b->n);
    unsigned char *cls = NULL;
    static Abuf a;
    int pw = pre_w(c), avail = W - pw;
    if (avail < 4) avail = 4;
    for (int y = 0; y < b->n; y++) {
        Line *l = &b->ln[y];
        cls = xrealloc(cls, l->len + 1);
        hl_line(b, y, y ? b->st[y - 1] : 0, cls);
        int i = 0, first = 1;
        do {
            Rich *p = pre(c);
            put(&a, p, 0, p->n, 0);
            ab_str(&a, "\033[0;48;5;236m ");
            int w = 1, cur = -1;
            while (i < l->len) {
                uint32_t cp;
                int kk = u8_dec(l->s + i, l->len - i, &cp);
                int cw = cp == '\t' ? 4 - (w - 1) % 4 : cp < 32 || cp == 0xFFFFFFFF ? 1 : cwidth(cp);
                if (w + cw > avail && w > 1) break;
                if (cls[i] != cur) { sgr_hl(&a, cls[i], 236); cur = cls[i]; }
                if (cp == '\t') for (int j = 0; j < cw; j++) ab_add(&a, " ", 1);
                else if (cp < 32 || cp == 0xFFFFFFFF) ab_add(&a, "?", 1);
                else ab_add(&a, l->s + i, kk);
                w += cw;
                i += kk;
            }
            ab_str(&a, "\033[0;48;5;236m");
            for (; w < avail; w++) ab_add(&a, " ", 1);
            emit(&a, ls[y < n ? y : n - 1].src);
            first = 0;
        } while (i < l->len);
        (void)first;
    }
    free(cls);
    buf_free(b);
}

static void table(L *ls, int n, Ctx *c, int W)
{
    enum { MAXC = 24 };
    const char *cs[MAXC]; int cn[MAXC];
    int nc = cells(&ls[0], cs, cn, MAXC);
    char align[MAXC] = { 0 };
    {
        int k = cells(&ls[1], cs, cn, MAXC);
        for (int j = 0; j < k && j < nc; j++) {
            int left = cn[j] && cs[j][0] == ':', right = cn[j] && cs[j][cn[j] - 1] == ':';
            align[j] = left && right ? 'c' : right ? 'r' : 'l';
        }
    }
    int nr = n - 1;                                 /* header + body rows (separator skipped) */
    Rich *cell = xrealloc(NULL, nr * nc * sizeof(Rich));
    memset(cell, 0, nr * nc * sizeof(Rich));
    int w[MAXC] = { 0 };
    for (int r = 0, li = 0; li < n; li++) {
        if (li == 1) continue;
        int k = cells(&ls[li], cs, cn, MAXC);
        for (int j = 0; j < nc; j++) {
            if (j < k) inl(&cell[r * nc + j], cs[j], cn[j], r == 0 ? S_B : 0);
            int cw = r_width(&cell[r * nc + j], 0, cell[r * nc + j].n);
            if (cw > w[j]) w[j] = cw;
        }
        r++;
    }
    int avail = W - pre_w(c), total = 1;
    for (int j = 0; j < nc; j++) { if (w[j] < 1) w[j] = 1; total += w[j] + 3; }
    while (total > avail) {
        int m = 0;
        for (int j = 1; j < nc; j++) if (w[j] > w[m]) m = j;
        if (w[m] <= 3) break;
        w[m]--; total--;
    }
    static Abuf a;
    const char *edge[3][3] = { { "\xe2\x94\x8c", "\xe2\x94\xac", "\xe2\x94\x90" },
                               { "\xe2\x94\x9c", "\xe2\x94\xbc", "\xe2\x94\xa4" },
                               { "\xe2\x94\x94", "\xe2\x94\xb4", "\xe2\x94\x98" } };
#define BORDER(e, src) do { Rich *p = pre(c); put(&a, p, 0, p->n, 0); style(&a, S_COL(CL_RULE), -1); \
        ab_str(&a, edge[e][0]); for (int j = 0; j < nc; j++) { for (int q = 0; q < w[j] + 2; q++) ab_str(&a, "\xe2\x94\x80"); \
        ab_str(&a, j < nc - 1 ? edge[e][1] : edge[e][2]); } emit(&a, src); } while (0)
    BORDER(0, ls[0].src);
    int **wr = xrealloc(NULL, nc * sizeof(int *)), *wn = xrealloc(NULL, nc * sizeof(int));
    for (int r = 0; r < nr; r++) {
        int h = 1, src = ls[r ? r + 1 : 0].src;
        for (int j = 0; j < nc; j++) {
            wr[j] = NULL;
            wn[j] = wrap(&cell[r * nc + j], w[j], &wr[j]);
            if (wn[j] > h) h = wn[j];
        }
        for (int line = 0; line < h; line++) {
            Rich *p = pre(c);
            put(&a, p, 0, p->n, 0);
            style(&a, S_COL(CL_RULE), -1);
            ab_str(&a, "\xe2\x94\x82");
            for (int j = 0; j < nc; j++) {
                Rich *t = &cell[r * nc + j];
                int s0 = 0, s1 = 0;
                if (line < wn[j]) { s0 = wr[j][2 * line]; s1 = wr[j][2 * line + 1]; }
                int tw = r_width(t, s0, s1), padl = 0;
                if (tw > w[j]) tw = w[j];
                if (align[j] == 'r') padl = w[j] - tw;
                else if (align[j] == 'c') padl = (w[j] - tw) / 2;
                ab_str(&a, "\033[0m ");
                for (int q = 0; q < padl; q++) ab_add(&a, " ", 1);
                put(&a, t, s0, s1, 0);
                ab_str(&a, "\033[0m");
                for (int q = padl + tw; q < w[j] + 1; q++) ab_add(&a, " ", 1);
                style(&a, S_COL(CL_RULE), -1);
                ab_str(&a, "\xe2\x94\x82");
            }
            emit(&a, src);
        }
        for (int j = 0; j < nc; j++) free(wr[j]);
        if (r == 0 && nr > 1) BORDER(1, src);
    }
    BORDER(2, ls[n - 1].src);
    for (int i = 0; i < nr * nc; i++) r_free(&cell[i]);
    free(cell); free(wr); free(wn);
}

static void paragraph(L *ls, int n, Ctx *c, int W, unsigned st)
{
    Abuf t = { 0 };
    for (int i = 0; i < n; i++) {
        const char *s = ls[i].s;
        int len = ls[i].n, a = 0;
        while (a < len && (s[a] == ' ' || s[a] == '\t')) a++;
        int hard = 0, e = len;
        if (e - a >= 2 && s[e - 1] == ' ' && s[e - 2] == ' ') hard = 1;
        while (e > a && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
        if (e > a && s[e - 1] == '\\' && i < n - 1) { hard = 1; e--; }
        ab_add(&t, s + a, e - a);
        if (i < n - 1) ab_add(&t, hard ? "\n" : " ", 1);
    }
    Rich r = { 0 };
    inl(&r, t.s ? t.s : "", t.n, st);
    free(t.s);
    emit_text(c, &r, W, ls[0].src, 0);
    r_free(&r);
}

static const char *bullets[] = { "\xe2\x80\xa2", "\xe2\x97\xa6", "\xe2\x96\xaa" };

static void blocks(L *ls, int n, Ctx *c, int W, int depth)
{
    int i = 0, any = 0, prev_list = 0, olcount = 0, gap = 0;
    while (i < n) {
        if (blank(&ls[i])) { i++; gap = 1; continue; }
        L *l = &ls[i];
        char fch; int flen, ord, ind, co, hl;
        int is_li = (co = list_item(l, &ord, &ind)) > 0 && ind < 4 + (depth ? 0 : 0);
        if (any && gap && !(prev_list && is_li)) emit_blank(c, l->src);
        if (!depth && any && !gap && heading(l)) emit_blank(c, l->src);
        any = 1;
        gap = 0;
        prev_list = 0;
        /* front matter */
        if (depth == 0 && l->src == 0 && l->n == 3 && !memcmp(l->s, "---", 3)) {
            int j = i + 1;
            while (j < n && !(ls[j].n >= 3 && (!memcmp(ls[j].s, "---", 3) || !memcmp(ls[j].s, "...", 3)))) j++;
            if (j < n) {
                for (int k = i + 1; k < j; k++) { Rich r = { 0 }; r_add(&r, ls[k].s, ls[k].n, S_DIM); emit_text(c, &r, W, ls[k].src, 0); r_free(&r); }
                i = j + 1;
                continue;
            }
        }
        if (fence(l, &fch, &flen)) {
            int fi = indent(l), a = fi + flen;
            while (a < l->n && l->s[a] == ' ') a++;
            int j = i + 1;
            for (; j < n; j++) {
                char c2; int l2;
                if (fence(&ls[j], &c2, &l2) && c2 == fch && l2 >= flen && blank(&(L){ ls[j].s + indent(&ls[j]) + l2, ls[j].n - indent(&ls[j]) - l2, 0 })) break;
            }
            L *body = xrealloc(NULL, (j - i) * sizeof(L));
            int bn = 0;
            for (int k = i + 1; k < j; k++) {
                int s = 0;
                while (s < fi && s < ls[k].n && ls[k].s[s] == ' ') s++;
                body[bn++] = (L){ ls[k].s + s, ls[k].n - s, ls[k].src };
            }
            if (!bn) body[bn++] = (L){ "", 0, l->src };
            code_block(body, bn, l->s + a, l->n - a, c, W);
            free(body);
            i = j < n ? j + 1 : n;
            continue;
        }
        if ((hl = heading(l))) {
            int a = indent(l) + hl, e = l->n;
            while (a < e && (l->s[a] == ' ' || l->s[a] == '\t')) a++;
            while (e > a && (l->s[e - 1] == ' ' || l->s[e - 1] == '#')) e--;
            if (e < l->n && e > a && l->s[e] == '#' && l->s[e - 1] != ' ') e = l->n;
            unsigned st = S_B | S_COL(hl == 1 ? CL_H1 : hl == 2 ? CL_H2 : hl == 3 ? CL_H3 : CL_H4);
            Rich r = { 0 };
            inl(&r, l->s + a, e - a, st);
            emit_text(c, &r, W, l->src, 0);
            r_free(&r);
            if (hl == 1) emit_rule(c, W, "\xe2\x94\x81", S_COL(CL_H1), l->src);
            else if (hl == 2) emit_rule(c, W, "\xe2\x94\x80", S_COL(CL_H2), l->src);
            i++;
            continue;
        }
        if (hrule(l)) { emit_rule(c, W, "\xe2\x94\x80", S_COL(CL_RULE), l->src); i++; continue; }
        if (quote(l)) {
            int j = i;
            L *q = xrealloc(NULL, (n - i) * sizeof(L));
            int qn = 0;
            while (j < n) {
                if (quote(&ls[j])) {
                    int a = indent(&ls[j]) + 1;
                    if (a < ls[j].n && ls[j].s[a] == ' ') a++;
                    q[qn++] = (L){ ls[j].s + a, ls[j].n - a, ls[j].src };
                } else if (!blank(&ls[j]) && qn && !blank(&q[qn - 1]) && !starts_block(&ls[j])) q[qn++] = ls[j];
                else break;
                j++;
            }
            Rich p = { 0 };
            unsigned qs = S_COL(CL_QUOTE);
            /* GitHub alerts: > [!NOTE] */
            static const struct { const char *tag, *label; int col; } alerts[] = {
                { "[!NOTE]", "Note", CL_NOTE }, { "[!TIP]", "Tip", CL_OK }, { "[!IMPORTANT]", "Important", CL_H3 },
                { "[!WARNING]", "Warning", CL_H1 }, { "[!CAUTION]", "Caution", CL_WARN },
            };
            int skip = 0;
            for (unsigned k = 0; k < sizeof alerts / sizeof alerts[0]; k++) {
                int tl = strlen(alerts[k].tag);
                if (qn && q[0].n >= tl && !strncasecmp(q[0].s, alerts[k].tag, tl)) {
                    qs = S_COL(alerts[k].col);
                    Rich t = { 0 }, bar = { 0 };
                    r_str(&bar, "\xe2\x94\x82 ", qs);
                    r_str(&t, alerts[k].label, S_B | qs);
                    Ctx k2 = { 0 };
                    r_cat(&k2.p1, c->used ? &c->p2 : &c->p1); r_cat(&k2.p1, &bar);
                    r_cat(&k2.p2, &c->p2); r_cat(&k2.p2, &bar);
                    emit_text(&k2, &t, W, q[0].src, 0);
                    c->used = 1;
                    r_free(&t); r_free(&bar); r_free(&k2.p1); r_free(&k2.p2);
                    skip = 1;
                }
            }
            r_str(&p, "\xe2\x94\x82 ", qs);
            Ctx save = *c;
            (void)save;
            if (qn - skip > 0) child(q + skip, qn - skip, c, &p, &p, W, depth + 1);
            r_free(&p);
            free(q);
            i = j;
            continue;
        }
        if (is_li) {
            int j = i + 1;
            L *it = xrealloc(NULL, (n - i) * sizeof(L));
            int in = 0;
            it[in++] = (L){ l->s + co, l->n - co, l->src };
            while (j < n) {
                L *m = &ls[j];
                if (blank(m)) {
                    int k = j + 1;
                    while (k < n && blank(&ls[k])) k++;
                    if (k < n && indent(&ls[k]) >= co) { for (; j < k; j++) it[in++] = (L){ "", 0, ls[j].src }; continue; }
                    break;
                }
                int mi = indent(m);
                if (mi >= co) { it[in++] = (L){ m->s + co, m->n - co, m->src }; j++; continue; }
                if (starts_block(m) || blank(&it[in - 1])) break;
                it[in++] = (L){ m->s + mi, m->n - mi, m->src };             /* lazy continuation */
                j++;
            }
            Rich p1 = { 0 }, p2 = { 0 };
            char num[16];
            int task = it[0].n >= 3 && it[0].s[0] == '[' && strchr(" xX", it[0].s[1]) && it[0].s[2] == ']' &&
                       (it[0].n == 3 || it[0].s[3] == ' ');
            if (task) {
                int done = it[0].s[1] != ' ';
                r_str(&p1, done ? "[x] " : "[ ] ", done ? S_B | S_COL(CL_OK) : S_COL(CL_BULLET));
                r_str(&p2, "    ", 0);
                it[0].s += it[0].n > 3 ? 4 : 3;
                it[0].n -= it[0].n > 3 ? 4 : 3;
            } else if (ord < 0) {
                r_str(&p1, bullets[depth % 3], S_COL(CL_BULLET));
                r_str(&p1, " ", 0);
                r_str(&p2, "  ", 0);
            } else {
                if (!prev_list || !olcount) olcount = ord;
                snprintf(num, sizeof num, "%d. ", olcount++);
                r_str(&p1, num, S_COL(CL_BULLET));
                for (int k = 0; num[k]; k++) r_str(&p2, " ", 0);
            }
            if (ord < 0) olcount = 0;
            child(it, in, c, &p1, &p2, W, depth + 1);
            r_free(&p1); r_free(&p2);
            free(it);
            i = j;
            prev_list = 1;
            continue;
        }
        olcount = 0;
        if (i + 1 < n && memchr(l->s, '|', l->n) && table_sep(&ls[i + 1])) {
            int j = i + 2;
            while (j < n && !blank(&ls[j]) && memchr(ls[j].s, '|', ls[j].n)) j++;
            table(ls + i, j - i, c, W);
            i = j;
            continue;
        }
        if (indent(l) >= 4) {
            int j = i;
            while (j < n && (indent(&ls[j]) >= 4 || blank(&ls[j]))) j++;
            while (j > i && blank(&ls[j - 1])) j--;
            L *body = xrealloc(NULL, (j - i) * sizeof(L));
            for (int k = i; k < j; k++) body[k - i] = (L){ ls[k].s + (ls[k].n >= 4 ? 4 : ls[k].n), ls[k].n >= 4 ? ls[k].n - 4 : 0, ls[k].src };
            code_block(body, j - i, "", 0, c, W);
            free(body);
            i = j;
            continue;
        }
        if (l->n >= 4 && !memcmp(l->s + indent(l), "<!--", 4)) {
            int j = i;
            while (j < n && !find_str(ls[j].s, ls[j].n, 0, "-->")) j++;
            i = j + 1;
            continue;
        }
        /* paragraph, maybe a setext heading */
        int j = i + 1;
        while (j < n && !blank(&ls[j]) && !starts_block(&ls[j])) {
            if (j + 1 <= n && memchr(ls[j].s, '|', ls[j].n) && j + 1 < n && table_sep(&ls[j + 1])) break;
            const L *u = &ls[j];
            int k = indent(u), eq = 0, ok = u->n > k;
            for (int q = k; q < u->n; q++) { if (u->s[q] == '=') eq++; else if (u->s[q] != ' ') { ok = 0; break; } }
            if (ok && eq) break;
            j++;
        }
        int setext = 0;
        if (j < n && !blank(&ls[j])) {
            const L *u = &ls[j];
            int k = indent(u), ok = u->n > k && k < 4;
            char ch = ok ? u->s[k] : 0;
            for (int q = k; ok && q < u->n; q++) if (u->s[q] != ch && u->s[q] != ' ') ok = 0;
            if (ok && (ch == '=' || ch == '-')) setext = ch == '=' ? 1 : 2;
        }
        if (setext) {
            paragraph(ls + i, j - i, c, W, S_B | S_COL(setext == 1 ? CL_H1 : CL_H2));
            emit_rule(c, W, setext == 1 ? "\xe2\x94\x81" : "\xe2\x94\x80", S_COL(setext == 1 ? CL_H1 : CL_H2), ls[j].src);
            i = j + 1;
            continue;
        }
        paragraph(ls + i, j - i, c, W, 0);
        i = j;
    }
}

static void build(Buf *b, int W)
{
    for (int i = 0; i < nrows; i++) free(rows[i].s);
    nrows = 0;
    L *ls = xrealloc(NULL, b->n * sizeof(L));
    for (int y = 0; y < b->n; y++) ls[y] = (L){ b->ln[y].s, b->ln[y].len, y };
    Ctx c = { 0 };
    r_str(&c.p1, "", 0);
    r_str(&c.p2, "", 0);
    blocks(ls, b->n, &c, W, 0);
    r_free(&c.p1); r_free(&c.p2);
    free(ls);
    if (!nrows) { Abuf a = { 0 }; ab_str(&a, "\033[38;5;244m(empty)"); emit(&a, 0); free(a.s); }
}

void md_view(Buf *b)
{
    int W = -1, top = 0, first = 1;
    static Abuf row, st;
    for (;;) {
        ui_layout();
        int H = text_h(), w = C - ui_x0;
        if (w != W) {
            int src = nrows && !first ? rows[top < nrows ? top : nrows - 1].src : b->cy;
            W = w;
            build(b, W);
            top = 0;
            while (top + 1 < nrows && rows[top + 1].src <= src && rows[top].src < src) top++;
            first = 0;
        }
        if (top > nrows - H) top = nrows - H;
        if (top < 0) top = 0;
        scr_begin();
        if (ui_y0) { row.n = 0; menubar_row(&row); scr_row(0, &row); }
    if (ui_y0 > 1) { row.n = 0; tabs_row(&row); scr_row(1, &row); }
        for (int r = 0; r < H; r++) {
            row.n = 0;
            if (ui_x0) panel_row(&row, r, H);
            if (top + r < nrows) ab_str(&row, rows[top + r].s);
            else ab_str(&row, "\033[38;5;238m~");
            scr_row(ui_y0 + r, &row);
        }
        st.n = 0;
        int C = chrome_w(R - 1);
        ab_str(&st, "\033[0;1;38;5;16;48;5;114m PREVIEW \033[0;38;5;252;48;5;237m ");
        int sw = 10;
        char right[48];
        int pct = nrows <= H ? 100 : (top + H) * 100 / nrows;
        int rn = snprintf(right, sizeof right, " %d%%  Esc edit ", pct);
        if (msg[0]) { ab_str(&st, msg_err ? "\033[1;38;5;203m" : "\033[1;38;5;229m"); sw += ab_trunc(&st, msg, C - sw - rn); }
        else {
            const char *nm = b->path ? strrchr(b->path, '/') : NULL;
            sw += ab_trunc(&st, nm ? nm + 1 : b->path ? b->path : "untitled", C - sw - rn);
        }
        ab_str(&st, "\033[38;5;250m");
        while (sw < C - rn) { ab_add(&st, " ", 1); sw++; }
        ab_trunc(&st, right, C - sw);
        scr_row(R - 1, &st);
        scr_end(-1, 0);
        int k = getkey();
        msg[0] = 0;
        if (k == K_RESIZE) { get_size(); scr_invalidate(); W = -1; continue; }
        if (k == K_HUP || k == K_ESC || k == K_F4 || k == 'q' || k == CTRL('q') || k == K_ENTER || k == CTRL('c')) break;
        if (k == K_UP || k == 'k') top--;
        else if (k == K_DOWN || k == 'j') top++;
        else if (k == K_PGUP || k == K_BS || k == 'b') top -= H - 1;
        else if (k == K_PGDN || k == ' ') top += H - 1;
        else if (k == K_HOME || k == 'g' || k == (KM_CTRL | K_HOME)) top = 0;
        else if (k == K_END || k == 'G' || k == (KM_CTRL | K_END)) top = nrows;
        else if (k == CTRL('b')) { panel_show(!panel_shown()); W = -1; }
        else set_msg(0, "Preview is read-only: Esc to edit");
    }
    if (nrows) {
        if (top >= nrows) top = nrows - 1;
        b->cy = rows[top].src;
        b->cx = 0;
        b->sel = 0;
        b->top = b->cy;
        b->topsub = 0;
    }
    for (int i = 0; i < nrows; i++) free(rows[i].s);
    nrows = 0;
    scr_invalidate();
}

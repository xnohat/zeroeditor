/* Syntax highlighting: small table-driven highlighter, one line at a time.
 * The value carried between lines: 0 normal, 1 block comment, 2 """, 3 ''', 4 `, 5 markdown code fence */
#include "ze.h"
#include <ctype.h>

#define C_KW "if else for while do switch case default break continue return goto sizeof typedef struct union enum static extern const volatile inline register restrict"
#define CPP_KW " class public private protected virtual template typename namespace using new delete try catch throw operator friend this constexpr override final auto explicit mutable noexcept static_cast dynamic_cast reinterpret_cast const_cast"
#define C_TYPES "int char short long float double void signed unsigned bool size_t ssize_t off_t pid_t uint8_t uint16_t uint32_t uint64_t int8_t int16_t int32_t int64_t uintptr_t intptr_t FILE wchar_t"

const Lang langs[] = {
    { "Text", "", 0, 0, 0, 0, 0, 0, 0, M_CODE, 0 },
    { "C", ".c .h .ino", C_KW, C_TYPES, "NULL true false EOF stdin stdout stderr errno",
      "//", "/*", "*/", F_DQ | F_SQ | F_PRE | F_NUM | F_FUNC, M_CODE,
      "gcc -Wall -O1 -o /tmp/ze-run %f -lm && /tmp/ze-run" },
    { "C++", ".cpp .hpp .cc .cxx .hh .hxx", C_KW CPP_KW, C_TYPES " std string vector map unique_ptr shared_ptr",
      "NULL nullptr true false", "//", "/*", "*/", F_DQ | F_SQ | F_PRE | F_NUM | F_FUNC, M_CODE,
      "g++ -Wall -O1 -o /tmp/ze-run %f && /tmp/ze-run" },
    { "Python", ".py .pyw #!python", "and as assert async await break class continue def del elif else except finally for from global if import in is lambda nonlocal not or pass raise return try while with yield match case",
      "int str float bool list dict set tuple bytes object type self cls print len range open super isinstance",
      "None True False", "#", 0, 0, F_DQ | F_SQ | F_TRIPLE | F_NUM | F_FUNC | F_AT, M_CODE, "python3 %f" },
    { "JavaScript", ".js .mjs .cjs .jsx .ts .tsx #!node", "break case catch class const continue debugger default delete do else export extends finally for function if import in instanceof let new of return super switch this throw try typeof var void while with yield async await static get set from as interface type enum implements",
      "Array Object String Number Boolean Promise Map Set Date Math JSON console window document process require module",
      "true false null undefined NaN Infinity", "//", "/*", "*/", F_DQ | F_SQ | F_BT | F_NUM | F_FUNC, M_CODE, "node %f" },
    { "Shell", ".sh .bash .zsh .bashrc .profile .bash_profile .zshrc .bash_aliases #!sh #!bash #!zsh #!dash",
      "if then else elif fi for while until do done case esac in function return local export readonly declare unset shift exit break continue source alias set trap eval exec select time",
      "echo printf cd read test sudo grep sed awk cat ls rm cp mv mkdir chmod chown find xargs apt systemctl git make curl wget tar",
      "true false", "#", 0, 0, F_DQ | F_SQ | F_VAR | F_NUM | F_SHC, M_CODE, "bash %f" },
    { "Go", ".go", "break case chan const continue default defer else fallthrough for func go goto if import interface map package range return select struct switch type var",
      "bool byte complex64 complex128 error float32 float64 int int8 int16 int32 int64 rune string uint uint8 uint16 uint32 uint64 uintptr any",
      "true false nil iota", "//", "/*", "*/", F_DQ | F_SQ | F_BT | F_NUM | F_FUNC, M_CODE, "go run %f" },
    { "Rust", ".rs", "as async await break const continue crate dyn else enum extern fn for if impl in let loop match mod move mut pub ref return self Self static struct super trait type unsafe use where while",
      "i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize f32 f64 bool char str String Vec Option Result Box",
      "true false None Some Ok Err", "//", "/*", "*/", F_DQ | F_SQ | F_NUM | F_FUNC, M_CODE,
      "rustc -o /tmp/ze-run %f && /tmp/ze-run" },
    { "Java", ".java .kt", "abstract assert break case catch class continue default do else enum extends final finally for if implements import instanceof interface native new package private protected public return static super switch synchronized this throw throws try var void volatile while fun val",
      "boolean byte char double float int long short String Object Integer List Map System",
      "true false null", "//", "/*", "*/", F_DQ | F_SQ | F_NUM | F_FUNC | F_AT, M_CODE, "java %f" },
    { "Lua", ".lua #!lua", "and break do else elseif end for function goto if in local not or repeat return then until while",
      "print pairs ipairs table string math io os require type tostring tonumber", "true false nil",
      "--", "--[[", "]]", F_DQ | F_SQ | F_NUM | F_FUNC, M_CODE, "lua %f" },
    { "CSS", ".css .scss .less", "@media @import @font-face @keyframes @supports !important",
      0, "none auto inherit initial unset", 0, "/*", "*/", F_DQ | F_SQ | F_NUM | F_KEY, M_CODE, 0 },
    { "JSON", ".json .jsonc .geojson .webmanifest", 0, 0, "true false null", "//", "/*", "*/",
      F_DQ | F_NUM | F_KEY, M_CODE, 0 },
    { "Makefile", "Makefile makefile GNUmakefile .mk", "ifeq ifneq ifdef ifndef else endif include define endef export override .PHONY",
      0, 0, "#", 0, 0, F_VAR | F_SHC | F_KEY, M_CODE, "make" },
    { "Markdown", ".md .markdown .mdx", 0, 0, 0, 0, "<!--", "-->", 0, M_MD, 0 },
    { "Diff", ".diff .patch", 0, 0, 0, 0, 0, 0, 0, M_DIFF, 0 },
    { "Config", ".ini .conf .cfg .toml .yaml .yml .desktop .service .timer .socket .env .properties .gitconfig config",
      0, 0, "true false yes no on off null", "#", 0, 0, 0, M_INI, 0 },
    { "HTML", ".html .htm .xml .svg .xhtml .vue", 0, 0, 0, 0, "<!--", "-->", 0, M_HTML, "ztopen %f" },
};
const int nlangs = sizeof langs / sizeof langs[0];

static int word_in(const char *list, const char *w, int n)
{
    if (!list) return 0;
    for (const char *p = list; *p;) {
        const char *e = strchr(p, ' ');
        int k = e ? e - p : (int)strlen(p);
        if (k == n && !memcmp(p, w, n)) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

int lang_detect(const char *path, const char *first)
{
    if (first && first[0] == '#' && first[1] == '!') {
        for (int i = 1; i < nlangs; i++)
            for (const char *p = langs[i].match; (p = strstr(p, "#!")); p += 2) {
                const char *e = strchr(p, ' ');
                char w[32];
                int k = (e ? e - p : (int)strlen(p)) - 2;
                if (k <= 0 || k >= (int)sizeof w) continue;
                memcpy(w, p + 2, k); w[k] = 0;
                /* match "python", "python3", "env python3", "bash" but not "sh" inside "bash" */
                for (const char *q = first; (q = strstr(q, w)); q++)
                    if ((q[-1] == '/' || q[-1] == ' ') && !isalpha((unsigned char)q[k])) return i;
            }
    }
    if (!path) return 0;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    for (int i = 1; i < nlangs; i++) {
        if (word_in(langs[i].match, base, strlen(base))) return i;
        if (dot && word_in(langs[i].match, dot, strlen(dot))) return i;
    }
    if (!strncasecmp(base, "readme", 6)) return 13;   /* Markdown */
    return 0;
}

static int isw(int c) { return isalnum(c) || c == '_' || c >= 0x80; }

#define SET(a, e, c) do { if (out && (e) > (a)) memset(out + (a), c, (e) - (a)); } while (0)

static int starts(const char *s, int n, int i, const char *t)
{
    int k = strlen(t);
    return i + k <= n && !memcmp(s + i, t, k);
}

static int find(const char *s, int n, int from, const char *t)
{
    int k = strlen(t);
    for (int i = from; i + k <= n; i++) if (!memcmp(s + i, t, k)) return i;
    return -1;
}

/* end of a quoted string starting at i (index after the closing quote, or n) */
static int str_end(const char *s, int n, int i, char q, int esc)
{
    int j = i + 1;
    while (j < n && s[j] != q) j += (esc && s[j] == '\\') ? 2 : 1;
    return j < n ? j + 1 : -1;
}

static void hl_inline_md(const char *s, int n, int i, unsigned char *out)
{
    while (i < n) {
        char c = s[i];
        if (c == '`') {
            int e = find(s, n, i + 1, "`");
            if (e >= 0) { SET(i, e + 1, H_CODE); i = e + 1; continue; }
        } else if ((c == '*' || c == '_') && i + 1 < n && s[i + 1] != ' ') {
            int dbl = i + 1 < n && s[i + 1] == c;
            char t[3] = { c, dbl ? c : 0, 0 };
            int e = find(s, n, i + 1 + dbl, t);
            if (e > i + dbl && (c == '*' || i == 0 || !isw((unsigned char)s[i - 1]))) {
                SET(i, e + 1 + dbl, H_EMPH); i = e + 1 + dbl; continue;
            }
        } else if (c == '[') {
            int e = find(s, n, i + 1, "]");
            if (e > 0 && e + 1 < n && s[e + 1] == '(') {
                int f = find(s, n, e + 2, ")");
                if (f > 0) { SET(i, e + 1, H_LINK); SET(e + 1, f + 1, H_CMT); i = f + 1; continue; }
            }
        } else if (c == 'h' && (starts(s, n, i, "http://") || starts(s, n, i, "https://"))) {
            int e = i;
            while (e < n && s[e] != ' ' && s[e] != ')' && s[e] != '>') e++;
            SET(i, e, H_LINK); i = e; continue;
        }
        i++;
    }
}

static int hl_md(const char *s, int n, int st, unsigned char *out)
{
    int i = 0;
    while (i < n && i < 4 && s[i] == ' ') i++;
    int fence = starts(s, n, i, "```") || starts(s, n, i, "~~~");
    if (st == 5) { SET(0, n, H_CODE); return fence ? 0 : 5; }
    if (st == 1) {
        int e = find(s, n, 0, "-->");
        if (e < 0) { SET(0, n, H_CMT); return 1; }
        SET(0, e + 3, H_CMT);
        return 0;
    }
    if (fence) { SET(0, n, H_CODE); return 5; }
    if (starts(s, n, i, "<!--")) {
        int e = find(s, n, i + 4, "-->");
        SET(i, e < 0 ? n : e + 3, H_CMT);
        if (e < 0) return 1;
    }
    if (i < n && s[i] == '#') { SET(0, n, H_HEAD); return 0; }
    if (i < n && s[i] == '>') { SET(0, n, H_CMT); return 0; }
    if (n - i >= 3 && (s[i] == '-' || s[i] == '*' || s[i] == '_')) {
        int k = i;
        while (k < n && (s[k] == s[i] || s[k] == ' ')) k++;
        if (k == n) { SET(0, n, H_CMT); return 0; }
    }
    if (n - i >= 4 && s[i] == '|') { SET(0, n, H_NORM); }
    int j = i;
    if (j + 1 < n && (s[j] == '-' || s[j] == '*' || s[j] == '+') && s[j + 1] == ' ') { SET(j, j + 1, H_KW); j += 2; }
    else {
        int k = j;
        while (k < n && isdigit((unsigned char)s[k])) k++;
        if (k > j && k + 1 < n && (s[k] == '.' || s[k] == ')') && s[k + 1] == ' ') { SET(j, k + 1, H_KW); j = k + 2; }
    }
    if (starts(s, n, j, "[ ]") || starts(s, n, j, "[x]")) { SET(j, j + 3, H_KW); j += 3; }
    hl_inline_md(s, n, j, out);
    return 0;
}

static int hl_diff(const char *s, int n, unsigned char *out)
{
    int c = H_NORM;
    if (starts(s, n, 0, "+++") || starts(s, n, 0, "---") || starts(s, n, 0, "diff ") || starts(s, n, 0, "index ")) c = H_HEAD;
    else if (n && s[0] == '+') c = H_ADD;
    else if (n && s[0] == '-') c = H_DEL;
    else if (starts(s, n, 0, "@@")) c = H_HUNK;
    SET(0, n, c);
    return 0;
}

static void hl_value(const Lang *L, const char *s, int n, int i, unsigned char *out)
{
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i >= n) return;
    if (s[i] == '"' || s[i] == '\'') {
        int e = str_end(s, n, i, s[i], s[i] == '"');
        SET(i, e < 0 ? n : e, H_STR);
        return;
    }
    int e = n;
    while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
    if (word_in(L->consts, s + i, e - i)) { SET(i, e, H_CONST); return; }
    int k = i;
    if (k < e && (s[k] == '-' || s[k] == '+')) k++;
    int digits = k < e;
    for (; k < e; k++) if (!isdigit((unsigned char)s[k]) && s[k] != '.' && s[k] != '_') { digits = 0; break; }
    if (digits) SET(i, e, H_NUM);
}

static int hl_ini(const Lang *L, const char *s, int n, unsigned char *out)
{
    int i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i >= n) return 0;
    if (s[i] == '#' || s[i] == ';') { SET(i, n, H_CMT); return 0; }
    if (s[i] == '[') { SET(i, n, H_HEAD); return 0; }
    if (starts(s, n, i, "- ")) { SET(i, i + 1, H_KW); i += 2; }
    if (starts(s, n, i, "---")) { SET(i, n, H_CMT); return 0; }
    /* key = value / key: value */
    int k = i;
    while (k < n && s[k] != '=' && s[k] != ':' && s[k] != '"' && s[k] != '\'' && s[k] != ' ') k++;
    int k2 = k;
    while (k2 < n && s[k2] == ' ') k2++;
    if (k > i && k2 < n && (s[k2] == '=' || (s[k2] == ':' && (k2 + 1 == n || s[k2 + 1] == ' ')))) {
        SET(i, k, H_KEY);
        int v = k2 + 1;
        /* trailing " # comment" */
        int c = n;
        for (int j = v; j < n; j++) if (s[j] == '#' && s[j - 1] == ' ') { c = j; break; }
        hl_value(L, s, c, v, out);
        SET(c, n, H_CMT);
        return 0;
    }
    hl_value(L, s, n, i, out);
    return 0;
}

static int hl_html(const char *s, int n, int st, unsigned char *out)
{
    int i = 0;
    if (st == 1) {
        int e = find(s, n, 0, "-->");
        if (e < 0) { SET(0, n, H_CMT); return 1; }
        SET(0, e + 3, H_CMT);
        i = e + 3;
    }
    while (i < n) {
        if (starts(s, n, i, "<!--")) {
            int e = find(s, n, i + 4, "-->");
            if (e < 0) { SET(i, n, H_CMT); return 1; }
            SET(i, e + 3, H_CMT); i = e + 3; continue;
        }
        if (s[i] == '<') {
            int j = i + 1;
            if (j < n && (s[j] == '/' || s[j] == '!' || s[j] == '?')) j++;
            while (j < n && (isalnum((unsigned char)s[j]) || s[j] == '-' || s[j] == ':' || s[j] == '_')) j++;
            SET(i, j, H_TAG);
            i = j;
            while (i < n && s[i] != '>') {
                if (s[i] == '"' || s[i] == '\'') {
                    int e = str_end(s, n, i, s[i], 0);
                    SET(i, e < 0 ? n : e, H_STR); i = e < 0 ? n : e; continue;
                }
                if (isalpha((unsigned char)s[i])) {
                    int e = i;
                    while (e < n && (isalnum((unsigned char)s[e]) || s[e] == '-' || s[e] == ':' || s[e] == '_')) e++;
                    SET(i, e, H_ATTR); i = e; continue;
                }
                if (s[i] == '/' || s[i] == '?') SET(i, i + 1, H_TAG);
                i++;
            }
            if (i < n) { SET(i, i + 1, H_TAG); i++; }
            continue;
        }
        if (s[i] == '&') {
            int e = i + 1;
            while (e < n && e - i < 10 && (isalnum((unsigned char)s[e]) || s[e] == '#')) e++;
            if (e < n && s[e] == ';') { SET(i, e + 1, H_CONST); i = e + 1; continue; }
        }
        i++;
    }
    return 0;
}

int hl_line(Buf *b, int y, int st, unsigned char *out)
{
    const Lang *L = &langs[b->lang];
    Line *l = &b->ln[y];
    const char *s = l->s;
    int n = l->len, i = 0;
    SET(0, n, H_NORM);
    for (int k = 0; k < n; k++)
        if ((unsigned char)s[k] < 32 && s[k] != '\t') SET(k, k + 1, H_BAD);
    switch (L->mode) {
    case M_MD: return hl_md(s, n, st, out);
    case M_DIFF: return hl_diff(s, n, out);
    case M_INI: return hl_ini(L, s, n, out);
    case M_HTML: return hl_html(s, n, st, out);
    }
    if (!L->kw && !L->lc && !L->bs) return 0;   /* plain text */
    /* state-only pass: lines that cannot open a multi-line construct are skipped quickly */
    if (!out && !st && !(L->bs && memchr(s, L->bs[0], n)) && !((L->f & F_TRIPLE) && (memchr(s, '"', n) || memchr(s, '\'', n))) &&
        !((L->f & F_BT) && memchr(s, '`', n)))
        return 0;

    if (st == 1) {
        int e = find(s, n, 0, L->be);
        if (e < 0) { SET(0, n, H_CMT); return 1; }
        i = e + strlen(L->be);
        SET(0, i, H_CMT);
    } else if (st == 2 || st == 3) {
        int e = find(s, n, 0, st == 2 ? "\"\"\"" : "'''");
        if (e < 0) { SET(0, n, H_STR); return st; }
        i = e + 3;
        SET(0, i, H_STR);
    } else if (st == 4) {
        int e = str_end(s, n, -1, '`', 1);
        if (e < 0) { SET(0, n, H_STR); return 4; }
        SET(0, e, H_STR);
        i = e;
    }
    if (L->f & F_PRE) {
        int k = 0;
        while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < n && s[k] == '#' && i == 0) {
            int e = k + 1;
            while (e < n && (s[e] == ' ' || isalpha((unsigned char)s[e]))) e++;
            SET(k, e, H_PRE);
            i = e;
        }
    }
    int sep = 1;
    while (i < n) {
        unsigned char c = s[i];
        if (L->bs && starts(s, n, i, L->bs)) {
            int e = find(s, n, i + strlen(L->bs), L->be);
            if (e < 0) { SET(i, n, H_CMT); return 1; }
            e += strlen(L->be);
            SET(i, e, H_CMT); i = e; sep = 1; continue;
        }
        if (L->lc && starts(s, n, i, L->lc) && (!(L->f & F_SHC) || i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) {
            SET(i, n, H_CMT);
            return 0;
        }
        if ((L->f & F_TRIPLE) && (starts(s, n, i, "\"\"\"") || starts(s, n, i, "'''"))) {
            int e = find(s, n, i + 3, c == '"' ? "\"\"\"" : "'''");
            if (e < 0) { SET(i, n, H_STR); return c == '"' ? 2 : 3; }
            SET(i, e + 3, H_STR); i = e + 3; sep = 1; continue;
        }
        if ((c == '"' && (L->f & F_DQ)) || (c == '\'' && (L->f & F_SQ)) || (c == '`' && (L->f & F_BT))) {
            int e = str_end(s, n, i, c, !(c == '\'' && (L->f & F_SHC)));
            if (e < 0) {
                if (c == '`') { SET(i, n, H_STR); return 4; }
                if (c == '\'') { i++; sep = 1; continue; }     /* apostrophe, Rust lifetime... */
                e = n;
            }
            int k = e;
            while (k < n && s[k] == ' ') k++;
            SET(i, e, (L->f & F_KEY) && k < n && s[k] == ':' ? H_KEY : H_STR);
            i = e; sep = 1; continue;
        }
        if ((L->f & F_VAR) && c == '$' && i + 1 < n) {
            int e = i + 1;
            if (s[e] == '{' || s[e] == '(') {
                char cl = s[e] == '{' ? '}' : ')';
                while (e < n && s[e] != cl) e++;
                if (e < n) e++;
            } else if (isw((unsigned char)s[e])) {
                while (e < n && isw((unsigned char)s[e])) e++;
            } else e++;
            SET(i, e, H_VAR); i = e; sep = 1; continue;
        }
        if ((L->f & F_AT) && c == '@' && sep) {
            int e = i + 1;
            while (e < n && (isw((unsigned char)s[e]) || s[e] == '.')) e++;
            SET(i, e, H_PRE); i = e; sep = 1; continue;
        }
        if ((L->f & F_NUM) && sep && (isdigit(c) || (c == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1])))) {
            int e = i + 1;
            while (e < n && (isalnum((unsigned char)s[e]) || s[e] == '.' || s[e] == '_' ||
                             ((s[e] == '-' || s[e] == '+') && (s[e - 1] == 'e' || s[e - 1] == 'E')))) e++;
            SET(i, e, H_NUM); i = e; sep = 0; continue;
        }
        if (isw(c) || c == '@' || c == '!' || ((L->f & F_KEY) && c == '-' && sep && i + 1 < n && isalpha((unsigned char)s[i + 1]))) {
            int e = i + 1;
            while (e < n && (isw((unsigned char)s[e]) || ((L->f & F_KEY) && s[e] == '-'))) e++;
            if (sep) {
                int k = e;
                while (k < n && s[k] == ' ') k++;
                if (word_in(L->kw, s + i, e - i)) SET(i, e, H_KW);
                else if (word_in(L->types, s + i, e - i)) SET(i, e, H_TYPE);
                else if (word_in(L->consts, s + i, e - i)) SET(i, e, H_CONST);
                else if ((L->f & F_FUNC) && k < n && s[k] == '(') SET(i, e, H_FUNC);
                else if ((L->f & F_KEY) && k < n && s[k] == ':' && (k + 1 == n || s[k + 1] != ':')) SET(i, e, H_KEY);
            }
            i = e; sep = 0; continue;
        }
        sep = 1;
        i++;
    }
    return 0;
}

/* make sure b->st[0 .. upto] is computed */
void hl_states(Buf *b, int upto)
{
    if (upto >= b->n) upto = b->n - 1;
    if (b->stcap < b->n) {
        b->stcap = b->n + 256;
        b->st = xrealloc(b->st, b->stcap);
    }
    if (b->stvalid > b->n) b->stvalid = b->n;
    for (int y = b->stvalid; y <= upto; y++) b->st[y] = hl_line(b, y, y ? b->st[y - 1] : 0, NULL);
    if (upto + 1 > b->stvalid) b->stvalid = upto + 1;
}

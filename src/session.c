/* Session: keep every open file (unsaved text, undo history, cursor) on disk and bring it back on the next start.
 *
 * ~/.local/state/zeroeditor/session/
 *   lock      flock'd by the zedit that owns the session (a second zedit runs without one)
 *   index     the list of tabs; replaced atomically (temp file + fsync + rename)
 *   N.txt     text of a tab that differs from its file (or has no file)
 *   N.undo    undo/redo history of a tab
 * N only grows, so the index never points at a half-written file; files it no longer names are removed. */
#include "ze.h"
#include <fcntl.h>
#include <dirent.h>
#include <limits.h>
#include <sys/file.h>

int sess_on;
static char sdir[PATH_MAX];
static unsigned gen;
static Abuf last;                      /* index as last written */

int session_init(const char *statedir)
{
    char p[PATH_MAX + 16];
    snprintf(sdir, sizeof sdir, "%s/session", statedir);
    snprintf(p, sizeof p, "%s/lock", sdir);
    mkdirs(p);
    int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return 0;
    if (flock(fd, LOCK_EX | LOCK_NB)) { close(fd); return 0; }
    sess_on = 1;                       /* fd stays open: the lock lives as long as we do */
    return 1;
}

static void fpath(char *o, int cap, unsigned g, const char *ext) { snprintf(o, cap, "%s/%u.%s", sdir, g, ext); }

static int write_all(int fd, const char *s, size_t n)
{
    while (n) {
        ssize_t r = write(fd, s, n);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        s += r; n -= r;
    }
    return 0;
}

/* new file, contents on disk before we return */
static int put_file(const char *path, const char *s, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    int bad = write_all(fd, s, n) || fsync(fd);
    if (close(fd)) bad = 1;
    if (bad) unlink(path);
    return bad ? -1 : 0;
}

static char *get_file(const char *path, size_t *n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return NULL; }
    size_t cap = st.st_size + 1, k = 0;
    char *d = xrealloc(NULL, cap);
    for (;;) {
        if (k == cap) d = xrealloc(d, cap *= 2);
        ssize_t r = read(fd, d + k, cap - k);
        if (r < 0) { if (errno == EINTR) continue; free(d); close(fd); return NULL; }
        if (!r) break;
        k += r;
    }
    close(fd);
    *n = k;
    return d;
}

/* ---- undo history ---- */
static void put32(Abuf *a, uint32_t v) { ab_add(a, (char *)&v, 4); }

static void put_stack(Abuf *a, UStack *u)
{
    for (int i = 0; i < u->n; i++) {
        Undo *d = &u->v[i];
        ab_add(a, &d->type, 1);
        put32(a, d->y); put32(a, d->x); put32(a, d->len); put32(a, d->group); put32(a, d->id);
        put32(a, d->cy); put32(a, d->cx);
        ab_add(a, d->text, d->len);
    }
}

static int get32(const char **p, const char *e, uint32_t *v)
{
    if (e - *p < 4) return 0;
    memcpy(v, *p, 4);
    *p += 4;
    return 1;
}

static int get_stack(const char **p, const char *e, UStack *u, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        Undo d;
        uint32_t v[7];
        if (*p >= e) return 0;
        d.type = *(*p)++;
        for (int j = 0; j < 7; j++) if (!get32(p, e, &v[j])) return 0;
        d.y = v[0]; d.x = v[1]; d.len = v[2]; d.group = v[3]; d.id = v[4]; d.cy = v[5]; d.cx = v[6];
        if ((d.type != 'i' && d.type != 'd') || d.y < 0 || d.x < 0 || d.len < 0 || e - *p < d.len) return 0;
        d.text = xstrndup(*p, d.len);
        *p += d.len;
        if (u->n == u->cap) { u->cap = u->cap ? u->cap * 2 : 64; u->v = xrealloc(u->v, u->cap * sizeof(Undo)); }
        u->v[u->n++] = d;
        buf_ids_seen(d.id, d.group);
    }
    return 1;
}

static void drop_stack(UStack *u)
{
    for (int i = 0; i < u->n; i++) free(u->v[i].text);
    u->n = 0;
}

static int load_undo(Buf *b, unsigned g)
{
    char p[PATH_MAX + 32];
    size_t n;
    fpath(p, sizeof p, g, "undo");
    char *d = get_file(p, &n);
    if (!d) return 0;
    const char *s = d, *e = d + n;
    uint32_t nu, nr;
    int ok = n >= 4 && !memcmp(s, "ZEU1", 4) && (s += 4, get32(&s, e, &nu)) && get32(&s, e, &nr) &&
             get_stack(&s, e, &b->un, nu) && get_stack(&s, e, &b->re, nr);
    free(d);
    if (!ok) { drop_stack(&b->un); drop_stack(&b->re); }
    return ok;
}

/* ---- write ---- */
static int keep(Buf *b) { return b->path || b->n > 1 || (b->pack ? b->packn : (size_t)b->ln[0].len); }      /* empty untitled tabs are dropped */
static int need_txt(Buf *b) { return buf_dirty(b) || !b->path; }

static void ab_line(Abuf *a, const char *key, const char *v)
{
    if (strchr(v, '\n')) return;
    ab_fmt(a, "%s %s\n", key, v);
}

/* remove N.txt / N.undo files the index does not name */
static void sweep(void)
{
    DIR *d = opendir(sdir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        char *end;
        unsigned long g = strtoul(e->d_name, &end, 10);
        if (end == e->d_name || (strcmp(end, ".txt") && strcmp(end, ".undo") && strcmp(end, ".tmp"))) continue;
        int used = 0;
        for (int i = 0; i < nb && !used; i++)
            used = (!strcmp(end, ".txt") && B[i]->txt_gen == g) || (!strcmp(end, ".undo") && B[i]->undo_gen == g);
        if (!used) unlinkat(dirfd(d), e->d_name, 0);
    }
    closedir(d);
}

void session_write(void)
{
    if (!sess_on) return;
    char p[PATH_MAX + 32];
    int changed = 0;
    for (int i = 0; i < nb; i++) {
        Buf *b = B[i];
        if (!keep(b)) continue;
        if (!need_txt(b)) b->txt_gen = 0;
        else if (!b->txt_gen || b->txt_ver != b->ver) {
            int n;
            buf_wake(b);
            char *t = buf_text(b, 0, 0, b->n - 1, b->ln[b->n - 1].len, &n);
            fpath(p, sizeof p, ++gen, "txt");
            b->txt_gen = put_file(p, t, n) ? 0 : gen;
            b->txt_ver = b->ver;
            free(t);
            changed = 1;
        }
        if (!b->un.n && !b->re.n) b->undo_gen = 0;
        else if (!b->undo_gen || b->undo_ver != b->ver) {
            Abuf a = { 0 };
            ab_add(&a, "ZEU1", 4);
            put32(&a, b->un.n); put32(&a, b->re.n);
            put_stack(&a, &b->un);
            put_stack(&a, &b->re);
            fpath(p, sizeof p, ++gen, "undo");
            b->undo_gen = put_file(p, a.s, a.n) ? 0 : gen;
            b->undo_ver = b->ver;
            free(a.s);
            changed = 1;
        }
    }

    Abuf a = { 0 };
    int act = 0, k = 0;
    ab_fmt(&a, "zeroeditor-session 1\ngen %u\npanel %d\n", gen, panel_is_shown_cfg());
    if (panel_dir()[0]) ab_line(&a, "pdir", panel_dir());
    for (int i = 0; i < nb; i++) {
        Buf *b = B[i];
        if (!keep(b) || (b->path && strchr(b->path, '\n'))) continue;
        int dirty = buf_dirty(b);
        /* unsaved text that could not be written: don't let its history point into the file on disk */
        unsigned txt = need_txt(b) ? b->txt_gen : 0, undo = (txt || !dirty) ? b->undo_gen : 0;
        if (need_txt(b) && !txt && !b->path) continue;
        if (i == cb) act = k;
        k++;
        ab_str(&a, "buf\n");
        if (b->path) ab_line(&a, "path", b->path);
        ab_fmt(&a, "txt %u\nundo %u\ndirty %d %u\ncur %d %d\nview %d %d %d\n", txt, undo, dirty, b->saved_id,
               b->cy, b->cx, b->top, b->topsub, b->left);
        ab_fmt(&a, "opts %d %d %d %d %d\nmtime %d %lld %ld\n", b->wrap, b->iw, b->expand, b->crlf, b->eol,
               b->have_mtime, (long long)b->mtime.tv_sec, (long)b->mtime.tv_nsec);
        ab_line(&a, "lang", langs[b->lang].name);
        if (b->run[0]) ab_line(&a, "run", b->run);
    }
    ab_fmt(&a, "active %d\nend\n", act);

    if (a.n == last.n && !memcmp(a.s, last.s, a.n)) { free(a.s); if (changed) sweep(); return; }
    char tmp[PATH_MAX + 32], idx[PATH_MAX + 32];
    snprintf(tmp, sizeof tmp, "%s/index.tmp", sdir);
    snprintf(idx, sizeof idx, "%s/index", sdir);
    if (put_file(tmp, a.s, a.n) || rename(tmp, idx)) { unlink(tmp); free(a.s); return; }
    int dfd = open(sdir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) { fsync(dfd); close(dfd); }
    free(last.s);
    last = a;
    sweep();
}

/* ---- restore ---- */
typedef struct {
    char *path, *lang, *run;
    unsigned txt, undo, saved;
    int dirty, cy, cx, top, topsub, left, wrap, iw, expand, crlf, eol, have_mtime;
    long long msec; long mnsec;
} Rec;

static Buf *restore_one(Rec *r)
{
    Buf *b = buf_new();
    int from_disk = 0;
    if (r->txt) {
        char p[PATH_MAX + 32];
        size_t n;
        fpath(p, sizeof p, r->txt, "txt");
        char *d = get_file(p, &n);
        if (!d) { buf_free(b); return NULL; }
        buf_set_text(b, d, n);
        free(d);
    } else {
        if (!r->path || buf_load(b, r->path)) { buf_free(b); return NULL; }   /* file is gone */
        from_disk = 1;
    }
    b->path = r->path ? xstrdup(r->path) : NULL;
    buf_setup(b);
    if (r->lang)
        for (int i = 0; i < nlangs; i++) if (!strcmp(langs[i].name, r->lang)) { b->lang = i; break; }
    b->wrap = r->wrap; b->expand = r->expand; b->crlf = r->crlf; b->eol = r->eol;
    if (r->iw >= 1 && r->iw <= 16) b->iw = r->iw;
    if (r->run) snprintf(b->run, sizeof b->run, "%s", r->run);
    int same = !from_disk || (b->mtime.tv_sec == r->msec && b->mtime.tv_nsec == r->mnsec);
    if (!from_disk) {
        b->have_mtime = r->have_mtime;
        b->mtime.tv_sec = r->msec;
        b->mtime.tv_nsec = r->mnsec;
    }
    int hist = r->undo && same && load_undo(b, r->undo);
    if (hist) b->saved_id = r->saved;
    if (r->saved != ~0u) buf_ids_seen(r->saved, 0);
    if (r->dirty && !from_disk && !buf_dirty(b)) b->saved_id = ~0u;
    if (from_disk && !hist) b->saved_id = 0;
    b->txt_gen = r->txt; b->txt_ver = b->ver;
    b->undo_gen = hist ? r->undo : 0; b->undo_ver = b->ver;
    b->cy = r->cy; b->cx = r->cx;
    clampc(b);
    if (same) { b->top = r->top < b->n ? r->top : 0; b->topsub = r->topsub; b->left = r->left; }
    else center(b);
    return b;
}

int session_load(int *unsaved)
{
    *unsaved = 0;
    if (!sess_on) return 0;
    char p[PATH_MAX + 32];
    snprintf(p, sizeof p, "%s/index", sdir);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    char *l = NULL;
    size_t cap = 0;
    ssize_t n;
    Rec r;
    int in = 0, count = 0, start = nb, act = -1, ok = 0, pshow = 0;
    memset(&r, 0, sizeof r);
    if ((n = getline(&l, &cap, f)) <= 0 || strncmp(l, "zeroeditor-session 1", 20)) { free(l); fclose(f); return 0; }
    for (;;) {
        n = getline(&l, &cap, f);
        if (n > 0 && l[n - 1] == '\n') l[--n] = 0;
        int done = n < 0 || !strcmp(l, "end");
        if (in && (done || !strcmp(l, "buf"))) {
            Buf *b = restore_one(&r);
            if (b && !b->path && b->n == 1 && !b->ln[0].len) { buf_free(b); b = NULL; }   /* empty untitled */
            if (b) { add_buf(b); count++; *unsaved += buf_dirty(b); }
            free(r.path); free(r.lang); free(r.run);
            in = 0;
        }
        if (done) { ok = n >= 0; break; }
        if (!strcmp(l, "buf")) { memset(&r, 0, sizeof r); r.wrap = -1; r.eol = 1; in = 1; continue; }
        char *v = strchr(l, ' ');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(l, "gen")) { unsigned g = strtoul(v, NULL, 10); if (g > gen) gen = g; }
        else if (!strcmp(l, "active")) act = atoi(v);
        else if (!in && !strcmp(l, "pdir")) panel_set_dir(v, 0);
        else if (!in && !strcmp(l, "panel")) pshow = atoi(v);
        else if (!in) continue;
        else if (!strcmp(l, "path")) { free(r.path); r.path = xstrdup(v); }
        else if (!strcmp(l, "lang")) { free(r.lang); r.lang = xstrdup(v); }
        else if (!strcmp(l, "run")) { free(r.run); r.run = xstrdup(v); }
        else if (!strcmp(l, "txt")) r.txt = strtoul(v, NULL, 10);
        else if (!strcmp(l, "undo")) r.undo = strtoul(v, NULL, 10);
        else if (!strcmp(l, "dirty")) sscanf(v, "%d %u", &r.dirty, &r.saved);
        else if (!strcmp(l, "cur")) sscanf(v, "%d %d", &r.cy, &r.cx);
        else if (!strcmp(l, "view")) sscanf(v, "%d %d %d", &r.top, &r.topsub, &r.left);
        else if (!strcmp(l, "opts")) sscanf(v, "%d %d %d %d %d", &r.wrap, &r.iw, &r.expand, &r.crlf, &r.eol);
        else if (!strcmp(l, "mtime")) sscanf(v, "%d %lld %ld", &r.have_mtime, &r.msec, &r.mnsec);
    }
    free(l);
    fclose(f);
    (void)ok;
    if (start == 0 && count) cb = act >= 0 && act < count ? act : 0;
    if (pshow && count) panel_show(1);
    /* the snapshot files we just read are still the current ones; anything newer than gen is junk */
    DIR *d = opendir(sdir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) { unsigned g = strtoul(e->d_name, NULL, 10); if (g > gen) gen = g; }
        closedir(d);
    }
    return count;
}

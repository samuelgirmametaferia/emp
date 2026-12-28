#include "emp.h"

void *malloc(size_t);
int vsnprintf(char *, size_t, const char *, va_list);

static char *arena, *arena_end;
void *mem(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!arena || (size_t)(arena_end - arena) < n) {
        size_t chunk = n > 1 << 20 ? n : 1 << 20;
        arena = malloc(chunk);
        if (!arena) { host_report("out of memory\n", 14); host_abandon(); }
        arena_end = arena + chunk;
    }
    void *p = arena;
    arena += n;
    return memset(p, 0, n);
}

void vec_grow(void *vec, size_t item) {
    VEC(char) *v = vec;
    int cap = v->cap ? v->cap * 2 : 8;
    char *p = mem((size_t)cap * item);
    if (v->n) memcpy(p, v->at, (size_t)v->n * item);
    v->at = p;
    v->cap = cap;
}

static char *vfmt(const char *f, va_list ap, int *len) {
    va_list again;
    va_copy(again, ap);
    int n = vsnprintf(0, 0, f, ap);
    char *s = mem((size_t)n + 1);
    vsnprintf(s, (size_t)n + 1, f, again);
    va_end(again);
    if (len) *len = n;
    return s;
}
char *fmt(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    char *s = vfmt(f, ap, 0);
    va_end(ap);
    return s;
}
void put_bytes(Buf *b, const void *p, size_t n) {
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->n + n) cap *= 2;
        char *q = mem(cap);
        if (b->n) memcpy(q, b->at, b->n);
        b->at = q;
        b->cap = cap;
    }
    if (n) memcpy(b->at + b->n, p, n);
    b->n += n;
}
void put(Buf *b, const char *f, ...) {
    va_list ap;
    int n;
    va_start(ap, f);
    char *s = vfmt(f, ap, &n);
    va_end(ap);
    put_bytes(b, s, (size_t)n);
}

typedef struct Name { struct Name *next; size_t n; char s[]; } Name;
static Name *names[4096];
char *intern(const char *s, size_t n) {
    u32 h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ (u8)s[i]) * 16777619u;
    Name **at = &names[h & 4095];
    for (Name *e = *at; e; e = e->next)
        if (e->n == n && !memcmp(e->s, s, n)) return e->s;
    Name *e = mem(sizeof *e + n + 1);
    e->n = n;
    memcpy(e->s, s, n);
    e->next = *at;
    *at = e;
    return e->s;
}

// ---- messages ---------------------------------------------------------------------------
static Pos note_pos;
static char *note_text;

static void show(Buf *b, Pos p, const char *mark) {
    if (!p.file || !p.file->text) return;
    const char *text = p.file->text;
    int start = p.at, line = 1;
    while (start > 0 && text[start - 1] != '\n') --start;
    for (int i = 0; i < start; ++i) line += text[i] == '\n';
    int end = p.at;
    while (text[end] && text[end] != '\n') ++end;
    put(b, "  --> %s:%d:%d\n", p.file->name, line, p.at - start + 1);
    put(b, "%5d | %.*s\n      | ", line, end - start, text + start);
    for (int i = start; i < p.at; ++i) put(b, text[i] == '\t' ? "\t" : " ");
    int len = p.len < 1 ? 1 : p.len;
    if (p.at + len > end) len = end - p.at < 1 ? 1 : end - p.at;
    for (int i = 0; i < len; ++i) put(b, "%s", mark);
    put(b, "\n");
}
void explain(Pos p, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    note_text = vfmt(f, ap, 0);
    note_pos = p;
    va_end(ap);
}
void warn(const char *code, Pos p, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    Buf b = {0};
    put(&b, "warning[%s]: %s\n", code, vfmt(f, ap, 0));
    va_end(ap);
    show(&b, p, "~");
    host_report(b.at, b.n);
}
void fail(const char *code, Pos p, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    Buf b = {0};
    put(&b, "error[%s]: %s\n", code, vfmt(f, ap, 0));
    va_end(ap);
    show(&b, p, "^");
    if (note_text) {
        put(&b, "note: %s\n", note_text);
        show(&b, note_pos, "-");
    }
    note_text = 0;
    host_report(b.at, b.n);
    host_abandon();
}

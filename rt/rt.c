// The EMP runtime: memory, lists, printing and stopping. Compiled natively and to WebAssembly.
#include <stdint.h>
#include <stddef.h>
typedef uint8_t u8;
typedef int32_t i32;
typedef int64_t i64;
typedef uint64_t u64;

#ifdef __wasm__
#define API(name) __attribute__((export_name(#name)))
#define HOST(name) __attribute__((import_module("host"), import_name(#name)))
HOST(write) void host_write(const char *s, i32 n);
HOST(stop) _Noreturn void host_stop(const char *s, i32 n);
HOST(digits) i32 host_digits(double x, char *out);      // like 1.25e+3
HOST(line) i32 host_line(char *out, i32 room);
HOST(clock) double host_clock(void);
HOST(math) double host_math(i32 which, double a, double b);
#define memcpy __builtin_memcpy
#define memmove __builtin_memmove
#define memset __builtin_memset
#define memcmp compare_bytes
static int compare_bytes(const void *a, const void *b, size_t n) { const u8 *x = a, *y = b; for (; n; --n, ++x, ++y) if (*x != *y) return *x - *y; return 0; }
// A small allocator: freed blocks are kept in lists by size, rounded up to a power of two.
static u8 *top, *end;
static void *bins[32];
static int bin_of(size_t n) { int b = 4; while (((size_t)1 << b) < n) ++b; return b; }
static void *malloc(size_t n) {
    if (n > (1u << 30)) return 0;
    int b = bin_of(n + 8);
    if (bins[b]) { void **p = bins[b]; bins[b] = *p; return p; }
    extern u8 __heap_base;
    if (!top) { top = (u8 *)(((uintptr_t)&__heap_base + 15) & ~(uintptr_t)15); end = (u8 *)(__builtin_wasm_memory_size(0) << 16); }
    size_t size = (size_t)1 << b;
    if ((size_t)(end - top) < size) {
        size_t pages = (size - (size_t)(end - top) + 0xFFFF) >> 16;
        if (__builtin_wasm_memory_grow(0, pages) == (size_t)-1) return 0;
        end += pages << 16;
    }
    u8 *p = top + 8;
    *(i32 *)top = b;
    top += size;
    return p;
}
static void free(void *p) { if (p) { int b = *(i32 *)((u8 *)p - 8); *(void **)p = bins[b]; bins[b] = p; } }
static void out(const char *s, i64 n) { host_write(s, (i32)n); }
static _Noreturn void stop(const char *s, i64 n) { host_stop(s, (i32)n); }
#else
#define API(name)
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static char held[1 << 16];
static size_t nheld;
static void flush(void) { size_t at = 0; while (at < nheld) { ssize_t n = write(1, held + at, nheld - at); if (n <= 0) break; at += (size_t)n; } nheld = 0; }
static void out(const char *s, i64 n) {
    if (nheld + (size_t)n > sizeof held) flush();
    if ((size_t)n > sizeof held) { fwrite(s, 1, (size_t)n, stdout); fflush(stdout); return; }
    memcpy(held + nheld, s, (size_t)n);
    nheld += (size_t)n;
}
#include <setjmp.h>
#include <signal.h>
static sigjmp_buf chaos_back;
static volatile sig_atomic_t chaos_now;      // 1 while an unchecked version runs, 2 while its checked twin does
static _Noreturn void stop(const char *s, i64 n) { if (chaos_now == 1) siglongjmp(chaos_back, 1); flush(); fwrite(s, 1, (size_t)n, stderr); fputc('\n', stderr); _exit(101); }
static i32 host_digits(double x, char *s) {
    for (int p = 0; p < 17; ++p) { snprintf(s, 40, "%.*e", p, x); if (strtod(s, 0) == x) break; }
    return (i32)strlen(s);
}
#endif

typedef struct { char *at; i64 n, cap; } List;
typedef struct { const char *at; i64 n; } View;
#define FATAL(s) stop(s, sizeof(s) - 1)

API(emp_stack_full) void emp_stack_full(void) { FATAL("the stack is full: a function called itself too many times"); }
static i64 alive;
API(emp_alloc) void *emp_alloc(i64 n) {
    if (!n) return 0;
    void *p = malloc((size_t)n);
    if (!p) FATAL("out of memory");
    ++alive;
    return p;
}
// `alive` counts blocks not freed yet; checked at the end of --sanitize runs
API(emp_free) void emp_free(void *p) { alive -= p != 0; free(p); }
API(emp_copy) void emp_copy(void *to, const void *from, i64 n) { if (n) memcpy(to, from, (size_t)n); }
API(emp_zero) void emp_zero(void *p, i64 n) { if (n) memset(p, 0, (size_t)n); }

static void reserve(List *l, i64 want, i64 size) {
    if (want <= l->cap) return;
    i64 cap = l->cap ? l->cap * 2 : 4;
    if (cap < want) cap = want;
    char *p = emp_alloc(cap * size);
    if (l->n) memcpy(p, l->at, (size_t)(l->n * size));
    emp_free(l->at);
    l->at = p;
    l->cap = cap;
}
API(emp_grow) void *emp_grow(List *l, i64 size) { reserve(l, l->n + 1, size); return l->at + l->n++ * size; }
API(emp_open_gap) void *emp_open_gap(List *l, i64 i, i64 size) {
    reserve(l, l->n + 1, size);
    char *p = l->at + i * size;
    if (l->n > i) memmove(p + size, p, (size_t)((l->n - i) * size));
    ++l->n;
    return p;
}
API(emp_close_gap) void emp_close_gap(List *l, i64 i, i64 size) { char *p = l->at + i * size; --l->n; if (l->n > i) memmove(p, p + size, (size_t)((l->n - i) * size)); }
API(emp_extend) void emp_extend(List *l, const View *v) { if (!v->n) return; reserve(l, l->n + v->n, 1); memcpy(l->at + l->n, v->at, (size_t)v->n); l->n += v->n; }
API(emp_join) void emp_join(List *o, const View *a, const View *b) { *o = (List){0}; reserve(o, a->n + b->n, 1); emp_extend(o, a); emp_extend(o, b); }
API(emp_compare) i32 emp_compare(const View *a, const View *b) {
    i64 n = a->n < b->n ? a->n : b->n;
    int c = n ? memcmp(a->at, b->at, (size_t)n) : 0;
    return c ? (c < 0 ? -1 : 1) : a->n < b->n ? -1 : a->n > b->n;
}

// ---- printing: straight out, or into the innermost format! being built -------------------
static List text;
static i64 marks[64];
static int depth;
API(emp_text) void emp_text(const char *s, i64 n) { if (depth) emp_extend(&text, &(View){s, n}); else if (n) out(s, n); }
API(emp_begin) void emp_begin(void) { if (depth == 64) FATAL("format! is nested too deeply"); marks[depth++] = text.n; }
API(emp_end) void emp_end(List *o) {
    i64 from = marks[--depth], n = text.n - from;
    *o = (List){emp_alloc(n), n, n};
    emp_copy(o->at, text.at + from, n);
    text.n = from;
}
static i64 count(const char *s) { i64 n = 0; while (s[n]) ++n; return n; }
API(emp_panic) _Noreturn void emp_panic(const char *s, i64 n) {
    View more = {depth ? text.at + marks[depth - 1] : 0, depth ? text.n - marks[depth - 1] : 0};
    List m = {0};
    emp_extend(&m, &(View){"panic at ", 9});
    emp_extend(&m, &(View){s, n});
    emp_extend(&m, &more);
    stop(m.at, m.n);
}
static i64 digits(u64 n, char *end) { char *p = end; do *--p = (char)('0' + n % 10); while (n /= 10); return end - p; }
API(emp_uint) void emp_uint(u64 n) { char b[24]; i64 k = digits(n, b + 24); emp_text(b + 24 - k, k); }
API(emp_int) void emp_int(i64 n) { char b[24]; i64 k = digits(n < 0 ? 0 - (u64)n : (u64)n, b + 24); if (n < 0) b[24 - ++k] = '-'; emp_text(b + 24 - k, k); }
API(emp_char) void emp_char(i32 c) { char b = (char)c; emp_text(&b, 1); }
static void escaped(char c, char quote) {
    const char *s = c == '\n' ? "\\n" : c == '\t' ? "\\t" : c == '\r' ? "\\r" : c == '\\' ? "\\\\" : c == 0 ? "\\0" : 0;
    if (s) { emp_text(s, 2); return; }
    if (c == quote) emp_text("\\", 1);
    emp_text(&c, 1);
}
API(emp_quoted_char) void emp_quoted_char(i32 c) { emp_text("'", 1); escaped((char)c, '\''); emp_text("'", 1); }
API(emp_quoted) void emp_quoted(const char *s, i64 n) { emp_text("\"", 1); for (i64 i = 0; i < n; ++i) escaped(s[i], '"'); emp_text("\"", 1); }
API(emp_float) void emp_float(double x) {
    if (x != x) { emp_text("nan", 3); return; }
    if (x > 1.7976931348623157e308 || x < -1.7976931348623157e308) { emp_text(x < 0 ? "-inf" : "inf", x < 0 ? 4 : 3); return; }
    char raw[48], d[24], o[64];
    i32 n = host_digits(x, raw), i = 0, k = 0, m = 0, e = 0, sign;
    if (raw[0] == '-') { o[m++] = '-'; ++i; }
    for (; i < n && raw[i] != 'e'; ++i) if (raw[i] != '.') d[k++] = raw[i];
    sign = raw[i + 1] == '-' ? -1 : 1;
    for (i += 2; i < n; ++i) e = e * 10 + raw[i] - '0';
    e *= sign;
    while (k > 1 && d[k - 1] == '0') --k;
    if (e >= -5 && e < 16) {
        if (e < 0) { o[m++] = '0'; o[m++] = '.'; for (int z = -1; z > e; --z) o[m++] = '0'; for (int j = 0; j < k; ++j) o[m++] = d[j]; }
        else { for (int j = 0; j <= e || j < k; ++j) { if (j == e + 1) o[m++] = '.'; o[m++] = j < k ? d[j] : '0'; } if (k <= e + 1) { o[m++] = '.'; o[m++] = '0'; } }
        emp_text(o, m);
        return;
    }
    o[m++] = d[0];
    if (k > 1) { o[m++] = '.'; for (int j = 1; j < k; ++j) o[m++] = d[j]; }
    o[m++] = 'e';
    emp_text(o, m);
    emp_int(e);
}
static void num(List *m, i64 n) { char b[24]; i64 k = digits((u64)n, b + 24); emp_extend(m, &(View){b + 24 - k, k}); }
API(emp_out_of_range) _Noreturn void emp_out_of_range(const char *s, i64 n, i64 i, i64 len) {
    List m = {0};
    emp_extend(&m, &(View){"panic at ", 9});
    emp_extend(&m, &(View){s, n});
    const char *a = ": index ", *b = " is outside a list of ";
    emp_extend(&m, &(View){a, count(a)});
    if (i < 0) { emp_extend(&m, &(View){"-", 1}); num(&m, (i64)(0 - (u64)i)); } else num(&m, i);
    emp_extend(&m, &(View){b, count(b)});
    num(&m, len);
    stop(m.at, m.n);
}

// ---- numbers, input and time ------------------------------------------------------------
API(emp_to_int) i64 emp_to_int(double x, i64 lo, i64 hi) { if (x != x) return 0; if (x <= (double)lo) return lo; if (x >= (double)hi) return hi; return (i64)x; }
API(emp_to_uint) u64 emp_to_uint(double x, u64 lo, u64 hi) { if (!(x > 0)) return lo; if (x >= (double)hi) return hi; return (u64)x; }
#ifdef __wasm__
API(emp_math) double emp_math(i32 which, double a, double b) { return host_math(which, a, b); }
API(emp_clock) double emp_clock(void) { return host_clock(); }
API(emp_fmod) double emp_fmod(double a, double b) { return host_math(10, a, b); }
static i64 read_line(char *b, i64 room) { return host_line(b, (i32)room); }
API(emp_args) void emp_args(List *o) { *o = (List){0}; }
#else
double emp_math(i32 which, double a, double b) {
    switch (which) {
    case 0: return sqrt(a); case 1: return floor(a); case 2: return ceil(a); case 3: return round(a); case 4: return sin(a); case 5: return cos(a);
    case 6: return exp(a); case 7: return log(a); case 8: return pow(a, b); case 9: return atan2(a, b); case 10: return fmod(a, b); default: return tan(a);
    }
}
double emp_clock(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
double emp_fmod(double a, double b) { return fmod(a, b); }
static i64 read_line(char *b, i64 room) { flush(); if (!fgets(b, (int)room, stdin)) return -1; return (i64)strlen(b); }
static int argc_;
static char **argv_;
void emp_args(List *o) { *o = (List){0}; for (int i = 1; i < argc_; ++i) { List *s = emp_grow(o, sizeof(List)); *s = (List){0}; emp_extend(s, &(View){argv_[i], count(argv_[i])}); } }
#endif
// Reads a line without its end. The first byte of an option says whether there was one.
API(emp_read_line) void emp_read_line(u8 *o) {
    char b[4096];
    List l = {0};
    i64 n;
    bool_again:
    n = read_line(b, sizeof b);
    if (n < 0 && !l.n) { *o = 0; return; }
    if (n > 0) emp_extend(&l, &(View){b, n});
    if (n == (i64)sizeof b - 1 && b[n - 1] != '\n') goto bool_again;
    while (l.n && (l.at[l.n - 1] == '\n' || l.at[l.n - 1] == '\r')) --l.n;
    *o = 1;
    *(List *)(o + 8) = l;
}
API(emp_parse_float) i32 emp_parse_float(const View *v, double *out_) {
    double x = 0, place = 1;
    i64 i = 0;
    int seen = 0, e = 0, es = 1;
    double sign = 1;
    if (i < v->n && (v->at[i] == '-' || v->at[i] == '+')) sign = v->at[i++] == '-' ? -1 : 1;
    for (; i < v->n && v->at[i] >= '0' && v->at[i] <= '9'; ++i, ++seen) x = x * 10 + (v->at[i] - '0');
    if (i < v->n && v->at[i] == '.') for (++i; i < v->n && v->at[i] >= '0' && v->at[i] <= '9'; ++i, ++seen) { x = x * 10 + (v->at[i] - '0'); place *= 10; }
    if (!seen) return 0;
    x /= place;
    if (i < v->n && (v->at[i] == 'e' || v->at[i] == 'E')) {
        if (++i < v->n && (v->at[i] == '-' || v->at[i] == '+')) es = v->at[i++] == '-' ? -1 : 1;
        if (i == v->n) return 0;
        for (; i < v->n && v->at[i] >= '0' && v->at[i] <= '9' && e < 400; ++i) e = e * 10 + v->at[i] - '0';
        for (; e; --e) x = es > 0 ? x * 10 : x / 10;
    }
    if (i != v->n) return 0;
    *out_ = x * sign;
    return 1;
}
#ifndef __wasm__
// ---- chaos functions --------------------------------------------------------------------
// Runs the unchecked version. A crash or a panic in it is caught and the checked version answers
// instead. The first 8 runs and then about 1 in 64 are also compared with the checked version;
// after one wrong answer a function stays on the checked version. A bad write that neither crashes
// nor changes a compared answer goes unnoticed, which is why this is opt-in.
typedef void Go(void *args, void *out);
typedef struct { const char *name; Go *safe; i64 runs, compared, sampled, wrong, crashed; } Chaos;
static Chaos chaos_list[256];
static int nchaos;
static const int chaos_signals[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGTRAP};
static struct sigaction chaos_before[5];
static void chaos_caught(int sig) {
    if (chaos_now == 1) siglongjmp(chaos_back, 1);
    for (int i = 0; i < 5; ++i) if (chaos_signals[i] == sig) sigaction(sig, &chaos_before[i], 0);
    raise(sig);
}
static void chaos_start(void) {
    static char stack[1 << 16];
    sigaltstack(&(stack_t){.ss_sp = stack, .ss_size = sizeof stack}, 0);
    struct sigaction a = {.sa_handler = chaos_caught, .sa_flags = SA_ONSTACK | SA_NODEFER};
    for (int i = 0; i < 5; ++i) sigaction(chaos_signals[i], &a, &chaos_before[i]);
}
static int chaos_same(const void *a, const void *b, i32 is_float, i32 size) {
    if (!is_float) return !memcmp(a, b, (size_t)size);
    double x = size == 4 ? *(const float *)a : *(const double *)a, y = size == 4 ? *(const float *)b : *(const double *)b;
    if (x == y || (x != x && y != y)) return 1;
    return fabs(x - y) <= (size == 4 ? 1e-4 : 1e-9) * fmax(fabs(x), fabs(y));
}
void emp_chaos(Go *safe, Go *fast, void *args, void *out_, const char *name, i32 is_float, i32 size) {
    if (chaos_now) { (chaos_now == 1 ? fast : safe)(args, out_); return; }
    static Chaos *c;
    if (!c || c->safe != safe) {
        if (!nchaos) chaos_start();
        for (c = chaos_list; c < chaos_list + nchaos && c->safe != safe; ++c) {}
        if (c == chaos_list + 256) { c = 0; safe(args, out_); return; }
        if (c == chaos_list + nchaos) { ++nchaos; *c = (Chaos){.name = name, .safe = safe}; }
    }
    if (c->wrong) { safe(args, out_); return; }
    ++c->runs;
    static u64 seed;
    if (!seed) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); seed = (u64)t.tv_nsec | 1; }
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    i64 blocks = alive, texts = text.n;
    int d = depth;
    chaos_now = 1;
    if (sigsetjmp(chaos_back, 0)) {
        chaos_now = 0;
        alive = blocks; text.n = texts; depth = d;
        ++c->crashed;
        safe(args, out_);
        return;
    }
    fast(args, out_);
    chaos_now = 0;
    int sampled = seed % 64 == 0;
    if (c->runs > 8 && !sampled) return;
    u64 again = 0;
    chaos_now = 2;
    safe(args, &again);
    chaos_now = 0;
    ++c->compared;
    c->sampled += sampled;
    if (!chaos_same(out_, &again, is_float, size)) { ++c->wrong; memcpy(out_, &again, (size_t)size); }
}
static void chaos_report(void) {
    if (!getenv("EMP_CHAOS_REPORT")) return;
    for (Chaos *c = chaos_list; c < chaos_list + nchaos; ++c) {
        fprintf(stderr, "chaos %s: %lld runs, %lld compared, %lld wrong, %lld crashed", c->name, c->runs, c->compared, c->wrong, c->crashed);
        if (c->wrong) fprintf(stderr, "; moved to the checked version");
        else if (c->sampled) fprintf(stderr, "; wrong answers in under %.2g%% of runs (95%% confidence)", 100 * (1 - pow(0.05, 1.0 / (double)c->sampled)));
        fputc('\n', stderr);
    }
}
i32 emp_main(void);
int main(int argc, char **argv) { argc_ = argc; argv_ = argv; int r = emp_main(); emp_free(text.at);
    flush();
    chaos_report();
#ifdef EMP_COUNT
    if (alive) { fprintf(stderr, "%lld blocks were never freed\n", (long long)alive); r = 102; }
#endif
    return r;
 }
#endif

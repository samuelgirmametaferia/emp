// The compiler as a WebAssembly module. Every compilation uses a fresh copy of the module, so
// nothing is ever freed and global state never carries over.
#include "emp.h"
#define HOST(name) __attribute__((import_module("host"), import_name(#name)))
#define API(name) __attribute__((export_name(#name)))
HOST(report) void js_report(const char *s, size_t n);
HOST(abandon) _Noreturn void js_abandon(void);
HOST(number) double host_number(const char *s, size_t n);
void host_report(const char *s, size_t n) { js_report(s, n); }
void host_abandon(void) { js_abandon(); }

void *memcpy(void *a, const void *b, size_t n) { return __builtin_memcpy(a, b, n); }
void *memmove(void *a, const void *b, size_t n) { return __builtin_memmove(a, b, n); }
void *memset(void *a, int c, size_t n) { return __builtin_memset(a, c, n); }
int memcmp(const void *a, const void *b, size_t n) { const u8 *x = a, *y = b; for (; n; --n, ++x, ++y) if (*x != *y) return *x - *y; return 0; }
void *memchr(const void *a, int c, size_t n) { for (const u8 *x = a; n; --n, ++x) if (*x == (u8)c) return (void *)x; return 0; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) ++n; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) ++a, ++b; return (u8)*a - (u8)*b; }
int strncmp(const char *a, const char *b, size_t n) { for (; n && *a && *a == *b; --n) ++a, ++b; return n ? (u8)*a - (u8)*b : 0; }
char *strchr(const char *s, int c) { for (;; ++s) { if (*s == (char)c) return (char *)s; if (!*s) return 0; } }
char *strstr(const char *s, const char *t) { size_t n = strlen(t); for (; *s; ++s) if (!strncmp(s, t, n)) return (char *)s; return n ? 0 : (char *)s; }

API(alloc) void *malloc(size_t n) {
    extern u8 __heap_base;
    static u8 *top;
    if (!top) top = &__heap_base;
    top = (u8 *)(((uintptr_t)top + 15) & ~(uintptr_t)15);
    size_t have = __builtin_wasm_memory_size(0) << 16, want = (uintptr_t)top + n;
    if (want > have && __builtin_wasm_memory_grow(0, (want - have + 0xFFFF) >> 16) == (size_t)-1) __builtin_trap();
    u8 *p = top;
    top += n;
    return p;
}
double strtod(const char *s, char **end) { size_t n = strlen(s); if (end) *end = (char *)s + n; return host_number(s, n); }

// Covers the conversions the compiler uses: %s %.*s %c %d %5d %lld %llu %%.
int vsnprintf(char *out, size_t room, const char *f, va_list ap) {
    size_t n = 0;
    #define OUT(c) do { if (n + 1 < room) out[n] = (c); ++n; } while (0)
    for (; *f; ++f) {
        if (*f != '%') { OUT(*f); continue; }
        int width = 0, most = -1, longs = 0;
        for (++f; *f >= '0' && *f <= '9'; ++f) width = width * 10 + *f - '0';
        if (*f == '.') { most = va_arg(ap, int); f += 2; }
        while (*f == 'l') ++longs, ++f;
        if (*f == '%') OUT('%');
        else if (*f == 'c') OUT((char)va_arg(ap, int));
        else if (*f == 's') { const char *s = va_arg(ap, const char *); for (int i = 0; s[i] && i != most; ++i) OUT(s[i]); }
        else {
            i64 v = longs == 2 ? va_arg(ap, i64) : va_arg(ap, int);
            bool minus = *f == 'd' && v < 0;
            u64 u = minus ? 0 - (u64)v : (u64)v;
            char d[24];
            int k = 0;
            do d[k++] = (char)('0' + u % 10); while (u /= 10);
            if (minus) d[k++] = '-';
            for (int i = k; i < width; ++i) OUT(' ');
            while (k) { --k; OUT(d[k]); }
        }
    }
    if (room) out[n < room ? n : room - 1] = 0;
    return (int)n;
}
bool read_module(const char *from, const char *name, File *out) { (void)from; (void)name; (void)out; return false; }

// Returns the finished module; its length goes to *size. Errors go through host_report.
API(compile) const char *web_compile(const char *text, bool tests, size_t *size) {
    static File f = {"main.em", 0};
    f.text = text;
    compile(&f, tests);
    Buf b = {0};
    emit_wasm(&b);
    *size = b.n;
    return b.at;
}
// The LLVM IR and the record of lifetimes of the program just compiled.
API(ir) const char *web_ir(size_t *size) { Buf b = {0}; emit_llvm(&b); *size = b.n; return b.at; }
API(ledger) const char *web_ledger(size_t *size) { *size = lifetimes.n; return lifetimes.at; }

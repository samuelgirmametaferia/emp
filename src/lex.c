#include "emp.h"

double strtod(const char *, char **);

static bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c & 0x80); }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static int hex(char c) { return digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static void utf8(Buf *b, u32 c) {
    u8 s[4];
    int n = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    if (n == 1) s[0] = (u8)c;
    else {
        for (int i = n - 1; i > 0; --i, c >>= 6) s[i] = (u8)(0x80 | (c & 63));
        s[0] = (u8)((0xF00 >> n) | c);
    }
    put_bytes(b, s, (size_t)n);
}

// Reads one character of a literal, following escapes.
static int escaped(File *f, int i, Buf *out) {
    const char *t = f->text;
    if (t[i] != '\\') { put_bytes(out, t + i, 1); return i + 1; }
    Pos p = {f, i, 2};
    char c = t[i + 1];
    const char *from = "ntr0\\\"'{}", *to = "\n\t\r\0\\\"'{}", *at = c ? strchr(from, c) : 0;
    if (at) { put_bytes(out, to + (at - from), 1); return i + 2; }
    if (c == 'x' && hex(t[i + 2]) >= 0 && hex(t[i + 3]) >= 0) {
        char v = (char)(hex(t[i + 2]) * 16 + hex(t[i + 3]));
        put_bytes(out, &v, 1);
        return i + 4;
    }
    if (c == 'u' && t[i + 2] == '{') {
        u32 v = 0;
        for (i += 3; hex(t[i]) >= 0; ++i) v = v * 16 + (u32)hex(t[i]);
        if (t[i] == '}' && v < 0x110000) { utf8(out, v); return i + 1; }
    }
    fail("E301", p, "'\\%c' is not an escape sequence", c);
}

// A string may span lines. The indentation of the closing quote is removed from every line,
// along with the line breaks next to the quotes.
static void trim(Buf *b, File *f, Pos p, int close) {
    int indent = 0, i = close;
    while (i > 0 && (f->text[i - 1] == ' ' || f->text[i - 1] == '\t')) --i, ++indent;
    if (i == 0 || f->text[i - 1] != '\n' || i <= p.at) return;
    Buf out = {0};
    size_t at = b->n && b->at[0] == '\n' ? 1 : 0, end = b->n - (size_t)indent;
    if (end > at) --end;
    while (at < end) {
        size_t line = at;
        while (line < end && b->at[line] != '\n') ++line;
        if (line > at) {
            int skip = 0;
            while (skip < indent && at + (size_t)skip < line && (b->at[at + (size_t)skip] == ' ' || b->at[at + (size_t)skip] == '\t')) ++skip;
            if (skip < indent && at + (size_t)skip < line) fail("E300", p, "a line of this text is indented less than its closing quote");
            put_bytes(&out, b->at + at + skip, line - at - (size_t)skip);
        }
        if (line < end) put_bytes(&out, "\n", 1);
        at = line + 1;
    }
    *b = out;
}

static const char *const ops[] = {"..=", "?!!", "<<=", ">>=", "::", "->", "==", "!=", "<=", ">=", "&&", "||", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "!!", "!~", "..", 0};

Toks lex(File *f, int i, int to) {
    Toks out = {0};
    const char *t = f->text;
    for (bool space = false;;) {
        while (i < to && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) ++i, space = true;
        if (i < to && t[i] == '/' && t[i + 1] == '/') { while (i < to && t[i] != '\n') ++i; space = true; continue; }
        if (i < to && t[i] == '/' && t[i + 1] == '*') {
            int depth = 0, start = i;
            do {
                if (i >= to) fail("E001", (Pos){f, start, 2}, "this comment is never closed");
                if (t[i] == '/' && t[i + 1] == '*') ++depth, i += 2;
                else if (t[i] == '*' && t[i + 1] == '/') --depth, i += 2;
                else ++i;
            } while (depth);
            space = true;
            continue;
        }
        Tok k = {.p = {f, i, 0}, .space = space};
        if (i >= to) { push(&out, k); return out; }
        int start = i;
        char c = t[i];
        bool raw = c == 'r' && t[i + 1] == '"', interp = c == 'f' && t[i + 1] == '"';
        if (c == '"' || raw || interp) {
            Buf b = {0};
            i += c == '"' ? 1 : 2;
            int body = i;
            while (i < to && t[i] != '"') {
                if (raw) put_bytes(&b, t + i++, 1);
                else if (interp || t[i] == '\\') {     // holes are read later, so keep escaped braces recognisable
                    if (t[i] == '\\' && (t[i + 1] == '{' || t[i + 1] == '}')) { put_bytes(&b, t + i, 2); i += 2; }
                    else i = escaped(f, i, &b);
                } else put_bytes(&b, t + i++, 1);
            }
            if (i >= to) fail("E302", (Pos){f, start, i - start}, "this text is never closed");
            trim(&b, f, (Pos){f, start, 1}, i);
            k.k = interp ? T_FSTR : T_STR;
            k.s = b.n ? b.at : "";
            k.len = (int)b.n;
            k.n = (u64)body;
            ++i;
        } else if (letter(c)) {
            while (i < to && (letter(t[i]) || digit(t[i]))) ++i;
            k.k = T_NAME;
            k.s = intern(t + start, (size_t)(i - start));
        } else if (digit(c)) {
            int base = c == '0' && t[i + 1] == 'x' ? 16 : c == '0' && t[i + 1] == 'b' ? 2 : 10;
            k.k = T_INT;
            if (base != 10) i += 2;
            for (; hex(t[i]) >= 0 || t[i] == '_'; ++i) {
                if (t[i] == '_') continue;
                if (hex(t[i]) >= base) break;
                u64 next = k.n * (u64)base + (u64)hex(t[i]);
                if (k.n > (UINT64_MAX - (u64)hex(t[i])) / (u64)base) fail("E002", (Pos){f, start, i - start}, "this number does not fit in 64 bits");
                k.n = next;
            }
            if (base == 10 && ((t[i] == '.' && digit(t[i + 1])) || t[i] == 'e')) {
                char *end, clean[64];
                int n = 0;
                for (int j = start; n < 63 && (digit(t[j]) || t[j] == '_' || (t[j] == '.' && digit(t[j + 1])) || t[j] == 'e' || ((t[j] == '-' || t[j] == '+') && t[j - 1] == 'e')); ++j, i = j)
                    if (t[j] != '_') clean[n++] = t[j];
                clean[n] = 0;
                k.f = strtod(clean, &end);
                k.k = T_FLOAT;
            }
            if (letter(t[i])) fail("E002", (Pos){f, start, i - start + 1}, "this is not a number");
        } else if (c == '\'') {
            Buf b = {0};
            i = escaped(f, i + 1, &b);
            while (i < to && (t[i] & 0xC0) == 0x80) put_bytes(&b, t + i++, 1);
            if (t[i] != '\'' && letter(t[i])) {
                int e = i;
                while (e < to && t[e] != '\'' && t[e] != '\n') ++e;
                if (e < to && t[e] == '\'') fail("E003", (Pos){f, start, e - start + 1}, "text is written with double quotes. Single quotes hold one character, like 'a'");
            }
            if (t[i] != '\'') fail("E003", (Pos){f, start, i - start + 1}, "a character is written like 'a'");
            if (b.n != 1) fail("E003", (Pos){f, start, i - start + 1}, "a char is one byte; use text for this symbol");
            ++i;
            k.k = T_CHAR;
            k.n = (u8)b.at[0];
        } else {
            int n = 1;
            for (const char *const *o = ops; *o; ++o)
                if (!strncmp(t + i, *o, strlen(*o))) { n = (int)strlen(*o); break; }
            if (n == 1 && !strchr("+-*/%=<>!&|^~$#@?.,:;(){}[]", c)) fail("E004", (Pos){f, i, 1}, "'%c' has no meaning here", c);
            i += n;
            k.k = T_OP;
            k.s = intern(t + start, (size_t)n);
        }
        k.p.len = i - start;
        push(&out, k);
        space = false;
    }
}

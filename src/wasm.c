// Writes the module as a WebAssembly binary. Memory and the runtime come from rt.wasm, so the
// module imports them; its text constants and its stack live in space the runtime hands out.
#include "emp.h"

enum { I32 = 0x7F, I64 = 0x7E, F32 = 0x7D, F64 = 0x7C };
static const u8 TY[] = {0, I32, I64, F32, F64, I32};
static Buf *o;
static Func *f;
static int *local, *place, frame, base_local, *data_at;
static VEC(int) labels;                 // the open constructs, by label
static VEC(Buf) sig_bytes;
typedef struct { const char *name; int sig; } Import;
static VEC(Import) imports;
static VEC(const char *) table;

static void byte(int b) { u8 c = (u8)b; put_bytes(o, &c, 1); }
static void uns(u64 n) { do { byte((int)(n & 127) | (n > 127 ? 128 : 0)); n >>= 7; } while (n); }
static void sgn(i64 n) { for (;;) { int b = n & 127; n >>= 7; if ((!n && !(b & 64)) || (n == -1 && (b & 64))) { byte(b); return; } byte(b | 128); } }
static int sig(const u8 *p, int n, u8 ret) {
    Buf b = {0}, *keep = o;
    o = &b;
    byte(0x60);
    int count = 0;
    for (int i = 0; i < n; ++i) count += p[i] != R_NONE;
    uns((u64)count);
    for (int i = 0; i < n; ++i) if (p[i]) byte(TY[p[i]]);
    byte(ret ? 1 : 0);
    if (ret) byte(TY[ret]);
    o = keep;
    for (int i = 0; i < sig_bytes.n; ++i) if (sig_bytes.at[i].n == b.n && !memcmp(sig_bytes.at[i].at, b.at, b.n)) return i;
    push(&sig_bytes, b);
    return sig_bytes.n - 1;
}
static int call_sig(Ins *i) {
    u8 *p = mem((size_t)i->nargs + 1);
    for (int a = 0; a < i->nargs; ++a) p[a] = f->regs.at[i->args[a]];
    return sig(p, i->nargs, i->reg);
}
static int find(const char *name) {
    static struct { const char *name; int at; } seen[1 << 14];
    size_t h = 5381;
    for (const char *c = name; *c; ++c) h = h * 33 + (u8)*c;
    for (h &= (1 << 14) - 1; seen[h].name; h = (h + 1) & ((1 << 14) - 1)) if (!strcmp(seen[h].name, name)) return seen[h].at;
    int at = -1;
    for (int i = 0; i < imports.n; ++i) if (!strcmp(imports.at[i].name, name)) at = i;
    for (int i = 0, n = imports.n; i < module.funcs.n; ++i) {
        if (module.funcs.at[i]->external) continue;
        if (!strcmp(module.funcs.at[i]->name, name)) at = n;
        ++n;
    }
    seen[h].name = name;
    seen[h].at = at;
    return at;
}
static void gather(Code *c) {           // what is imported, and what is called through a pointer
    for (int k = 0; k < c->n; ++k) {
        Ins *i = &c->at[k];
        if (i->op == O_SUB) gather(i->code);
        if (i->op == O_CALLPTR) call_sig(i);
        if (i->op == O_FNPTR) { bool seen = false; for (int t = 0; t < table.n; ++t) seen |= !strcmp(table.at[t], i->name); if (!seen) push(&table, i->name); }
        if (i->op != O_CALL) continue;
        bool own = false;
        for (int j = 0; j < module.funcs.n && !own; ++j) own = !module.funcs.at[j]->external && !strcmp(module.funcs.at[j]->name, i->name);
        for (int j = 0; j < imports.n && !own; ++j) own = !strcmp(imports.at[j].name, i->name);
        if (!own) push(&imports, ((Import){i->name, call_sig(i)}));
    }
}

static void get(int r) { byte(0x20); uns((u64)local[r]); }
static void set(int r) { byte(0x21); uns((u64)local[r]); }
static void con32(i64 n) { byte(0x41); sgn((int32_t)n); }
static bool in_memory(int s) { return f->slots.at[s].addressed; }
static void address(int s) { byte(0x20); uns((u64)base_local); if (place[s]) { con32(place[s]); byte(0x6A); } }
static void loads(int size, int reg, bool sign, u64 off) {
    int op = reg == R_I64 ? 0x29 : reg == R_F32 ? 0x2A : reg == R_F64 ? 0x2B : size == 1 ? (sign ? 0x2C : 0x2D) : size == 2 ? (sign ? 0x2E : 0x2F) : 0x28;
    byte(op); byte(0); uns(off);
}
static void stores(int size, int reg, u64 off) {
    int op = reg == R_I64 ? 0x37 : reg == R_F32 ? 0x38 : reg == R_F64 ? 0x39 : size == 1 ? 0x3A : size == 2 ? 0x3B : 0x36;
    byte(op); byte(0); uns(off);
}
static void narrow_index(int r) { get(r); if (f->regs.at[r] == R_I64) byte(0xA7); }
static void jump(int op, int label) { int d = 0; while (labels.at[labels.n - 1 - d] != label) ++d; byte(op); uns((u64)d); }
static void epilogue(void) { if (frame) { byte(0x20); uns((u64)base_local); con32(frame); byte(0x6A); byte(0x24); uns(0); } }

static void code(Code *c) {
    static const u8 IB[] = {0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76}, LB[] = {0x7C, 0x7D, 0x7E, 0x7F, 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88};
    static const u8 IC[] = {0x46, 0x47, 0x48, 0x4C, 0x4A, 0x4E, 0x49, 0x4D, 0x4B, 0x4F}, LC[] = {0x51, 0x52, 0x53, 0x57, 0x55, 0x59, 0x54, 0x58, 0x56, 0x5A};
    static const u8 FC[] = {0, 1, 2, 4, 3, 5, 2, 4, 3, 5};
    for (int k = 0; k < c->n; ++k) {
        Ins *i = &c->at[k];
        switch ((Op)i->op) {
        case O_SUB: code(i->code); break;
        case O_INT: if (i->reg == R_I64) { byte(0x42); sgn(i->n); } else con32(i->n); set(i->d); break;
        case O_FLOAT: if (i->reg == R_F32) { float x = (float)i->f; byte(0x43); put_bytes(o, &x, 4); } else { byte(0x44); put_bytes(o, &i->f, 8); } set(i->d); break;
        case O_SLOT: address(i->a); set(i->d); break;
        case O_DATA: byte(0x23); uns(1); if (data_at[i->a]) { con32(data_at[i->a]); byte(0x6A); } set(i->d); break;
        case O_FNPTR: { int t = 0; while (strcmp(table.at[t], i->name)) ++t; con32(t); set(i->d); break; }
        case O_LOAD: {
            static const int size[] = {1, 2, 4, 8, 4, 8, 4};
            get(i->a);
            loads(size[i->mem], f->regs.at[i->d], i->sign, (u64)i->n);
            set(i->d);
            break;
        }
        case O_STORE: {
            static const int size[] = {1, 2, 4, 8, 4, 8, 4};
            get(i->a); get(i->b);
            stores(size[i->mem], f->regs.at[i->b], (u64)i->n);
            break;
        }
        case O_GET:
            if (in_memory(i->a)) { byte(0x20); uns((u64)base_local); loads(f->slots.at[i->a].size, f->regs.at[i->d], f->slots.at[i->a].sign, (u64)place[i->a]); }
            else { byte(0x20); uns((u64)place[i->a]); }
            set(i->d);
            break;
        case O_SET:
            if (in_memory(i->a)) { byte(0x20); uns((u64)base_local); get(i->b); stores(f->slots.at[i->a].size, f->regs.at[i->b], (u64)place[i->a]); }
            else { get(i->b); byte(0x21); uns((u64)place[i->a]); }
            break;
        case O_BIN:
            if (i->reg == R_PTR) { get(i->a); narrow_index(i->b); byte(0x6A); set(i->d); break; }
            get(i->a); get(i->b);
            if (i->reg == R_F32 || i->reg == R_F64) byte((i->reg == R_F32 ? 0x92 : 0xA0) + (i->sub == B_UDIV ? B_SDIV : i->sub));
            else byte(i->reg == R_I64 ? LB[i->sub] : IB[i->sub]);
            set(i->d);
            break;
        case O_CMP: {
            int at = i->sub - B_EQ;
            get(i->a); get(i->b);
            byte(i->reg == R_F32 ? 0x5B + FC[at] : i->reg == R_F64 ? 0x61 + FC[at] : i->reg == R_I64 ? LC[at] : IC[at]);
            set(i->d);
            break;
        }
        case O_CONV: {
            int from = f->regs.at[i->a], to = i->reg, op = 0;
            get(i->a);
            switch ((Conv)i->sub) {
            case C_ZEXT: op = 0xAD; break;
            case C_SEXT: op = 0xAC; break;
            case C_TRUNC: op = 0xA7; break;
            case C_S2F: op = to == R_F32 ? (from == R_I32 ? 0xB2 : 0xB4) : from == R_I32 ? 0xB7 : 0xB9; break;
            case C_U2F: op = to == R_F32 ? (from == R_I32 ? 0xB3 : 0xB5) : from == R_I32 ? 0xB8 : 0xBA; break;
            case C_FEXT: op = 0xBB; break;
            case C_FTRUNC: op = 0xB6; break;
            case C_NEG: op = to == R_F32 ? 0x8C : 0x9A; break;
            case C_PTR2INT: op = 0xAD; break;
            case C_INT2PTR: op = 0xA7; break;
            default: break;
            }
            byte(op);
            set(i->d);
            break;
        }
        case O_CALL: case O_CALLPTR:
            for (int a = 0; a < i->nargs; ++a) get(i->args[a]);
            if (i->op == O_CALL) { byte(0x10); uns((u64)find(i->name)); }
            else { int s = call_sig(i); get(i->a); byte(0x11); uns((u64)s); byte(0); }
            if (i->d >= 0) set(i->d);
            break;
        case O_COPY: get(i->a); get(i->b); con32(i->n); byte(0xFC); uns(10); byte(0); byte(0); break;
        case O_ZERO: get(i->a); con32(0); con32(i->n); byte(0xFC); uns(11); byte(0); break;
        case O_BLOCK: byte(0x02); byte(0x40); push(&labels, i->a); break;
        case O_LOOP: byte(0x03); byte(0x40); push(&labels, i->a); break;
        case O_IF: get(i->a); byte(0x04); byte(0x40); push(&labels, -1); break;
        case O_ELSE: byte(0x05); break;
        case O_END: byte(0x0B); --labels.n; break;
        case O_BR: jump(0x0C, i->a); break;
        case O_BRIF: get(i->b); jump(0x0D, i->a); break;
        case O_RET: epilogue(); if (i->a >= 0) get(i->a); byte(0x0F); break;
        case O_TRAP: byte(0x00); break;
        }
    }
}

static void section(int id, Buf *b) { byte(id); uns(b->n); put_bytes(o, b->at, b->n); }
static void text(const char *s) { uns(strlen(s)); put_bytes(o, s, strlen(s)); }
static void function(Func *fn) {
    f = fn;
    local = mem(sizeof *local * (size_t)(f->regs.n + 1));
    place = mem(sizeof *place * (size_t)(f->slots.n + 1));
    int next = 0;
    for (int r = 0; r < f->nparams; ++r) if (f->params[r]) local[r] = next++;
    Buf decl = {0}, *keep = o;
    int groups = 0;
    o = &decl;
    // Locals are grouped by type, which keeps the header short.
    for (int t = R_I32; t <= R_PTR; ++t) {
        int count = 0;
        for (int r = f->nparams; r < f->regs.n; ++r) if (f->regs.at[r] == t) { local[r] = next++; ++count; }
        for (int s = 0; s < f->slots.n; ++s) if (!in_memory(s) && f->slots.at[s].reg == t) { place[s] = next++; ++count; }
        if (t == R_PTR) { base_local = next++; ++count; }
        if (count) { uns((u64)count); byte(TY[t]); ++groups; }
    }
    frame = 0;
    for (int s = 0; s < f->slots.n; ++s) {
        if (!in_memory(s)) continue;
        int a = f->slots.at[s].align > 0 ? f->slots.at[s].align : 1;
        frame = (frame + a - 1) / a * a;
        place[s] = frame;
        frame += f->slots.at[s].size;
    }
    frame = (frame + 15) & ~15;
    Buf body = {0};
    o = &body;
    uns((u64)groups);
    put_bytes(o, decl.at, decl.n);
    if (frame) {                                // the stack grows down and stops at a fixed limit
        byte(0x23); uns(0); con32(frame); byte(0x6B); byte(0x22); uns((u64)base_local); byte(0x24); uns(0);
        byte(0x20); uns((u64)base_local); byte(0x23); uns(2); byte(0x49); byte(0x04); byte(0x40); byte(0x10); uns((u64)find("emp_stack_full")); byte(0x00); byte(0x0B);
    }
    code(f->code);
    byte(0x00);
    byte(0x0B);
    o = keep;
    uns(body.n);
    put_bytes(o, body.at, body.n);
}
void emit_wasm(Buf *out) {
    o = out;
    put_bytes(o, "\0asm\1\0\0\0", 8);
    data_at = mem(sizeof *data_at * (size_t)(module.data.n + 1));
    int size = 0;
    for (int i = 0; i < module.data.n; ++i) { data_at[i] = size; size += (int)module.data.at[i].n; }
    push(&imports, ((Import){"emp_stack_full", sig(0, 0, 0)}));
    int own = 0;
    for (int i = 0; i < module.funcs.n; ++i) if (!(f = module.funcs.at[i])->external) { gather(f->code); sig(f->params, f->nparams, f->ret); ++own; }
    Buf b = {0}, *keep = o;
    #define SECTION(id) for (int once = (b = (Buf){0}, o = &b, 1); once; once = 0, o = keep, section(id, &b))
    SECTION(1) { uns((u64)sig_bytes.n); for (int i = 0; i < sig_bytes.n; ++i) put_bytes(o, sig_bytes.at[i].at, sig_bytes.at[i].n); }
    SECTION(2) {
        uns((u64)imports.n + 4);
        for (int i = 0; i < imports.n; ++i) { text("rt"); text(imports.at[i].name); byte(0); uns((u64)imports.at[i].sig); }
        text("rt"); text("memory"); byte(2); byte(0); uns(1);
        text("rt"); text("stack"); byte(3); byte(I32); byte(1);
        text("rt"); text("data"); byte(3); byte(I32); byte(0);
        text("rt"); text("limit"); byte(3); byte(I32); byte(0);
    }
    SECTION(3) { uns((u64)own); for (int i = 0; i < module.funcs.n; ++i) if (!(f = module.funcs.at[i])->external) uns((u64)sig(f->params, f->nparams, f->ret)); }
    SECTION(4) { uns(1); byte(0x70); byte(0); uns((u64)table.n); }
    SECTION(7) { uns(1); text("main"); byte(0); uns((u64)find("emp_main")); }
    if (table.n) SECTION(9) { uns(1); byte(0); con32(0); byte(0x0B); uns((u64)table.n); for (int i = 0; i < table.n; ++i) uns((u64)find(table.at[i])); }
    SECTION(10) { uns((u64)own); for (int i = 0; i < module.funcs.n; ++i) if (!module.funcs.at[i]->external) function(module.funcs.at[i]); }
    SECTION(11) {
        uns(1); byte(0); byte(0x23); uns(1); byte(0x0B); uns((u64)size);
        for (int i = 0; i < module.data.n; ++i) put_bytes(o, module.data.at[i].at, module.data.at[i].n);
    }
    // The page reads this to know how much room the constants need.
    SECTION(0) { text("emp.data"); uns((u64)size); }
}

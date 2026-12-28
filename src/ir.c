#include "lower.h"

Module module;
static int labels;

int add_data(const void *p, size_t n) {
    for (int i = 0; i < module.data.n; ++i)
        if (module.data.at[i].n == n && !memcmp(module.data.at[i].at, p, n)) return i;
    Buf b = {0};
    put_bytes(&b, p, n);
    push(&module.data, b);
    return module.data.n - 1;
}
Func *add_func(const char *name) {
    Func *f = mem(sizeof *f);
    f->name = name;
    f->code = mem(sizeof *f->code);
    push(&module.funcs, f);
    return f;
}
int new_label(void) { return ++labels; }
int reg(int type) { push(&F->f->regs, (u8)type); return F->f->regs.n - 1; }
Ins *emit(Op op) {
    push(F->out, ((Ins){.op = op, .d = -1, .a = -1, .b = -1, .c = -1}));
    return &last(F->out);
}
int emit_int(int type, i64 n) { int d = reg(type); Ins *i = emit(O_INT); i->d = d; i->reg = (u8)type; i->n = n; return d; }
int emit_bin(Bin op, int type, bool sign, int a, int b) {
    int d = reg(type);
    Ins *i = emit(O_BIN);
    i->sub = op; i->reg = (u8)type; i->sign = sign; i->d = d; i->a = a; i->b = b;
    return d;
}
int emit_cmp(Bin op, int a, int b) {
    int d = reg(R_I32);
    Ins *i = emit(O_CMP);
    i->sub = op; i->reg = F->f->regs.at[a]; i->d = d; i->a = a; i->b = b;
    return d;
}
int new_slot(int size, int align, int type) {
    push(&F->f->slots, ((Slot){size, align, type == R_NONE, (u8)type, false}));
    return F->f->slots.n - 1;
}
int slot_addr(int slot) {
    F->f->slots.at[slot].addressed = true;
    int d = reg(R_PTR);
    Ins *i = emit(O_SLOT);
    i->d = d; i->a = slot;
    return d;
}
int emit_load(Mem m, bool sign, int ptr, i64 off) {
    int d = reg(m == M_64 ? R_I64 : m == M_F32 ? R_F32 : m == M_F64 ? R_F64 : m == M_PTR ? R_PTR : R_I32);
    Ins *i = emit(O_LOAD);
    i->mem = m; i->sign = sign; i->d = d; i->a = ptr; i->n = off;
    return d;
}
void emit_store(Mem m, int ptr, i64 off, int v) { Ins *i = emit(O_STORE); i->mem = m; i->a = ptr; i->n = off; i->b = v; }
int emit_offset(int ptr, i64 off) { return off ? emit_bin(B_ADD, R_PTR, false, ptr, emit_int(R_I64, off)) : ptr; }
void emit_copy(int dst, int src, i64 n) { if (n) { Ins *i = emit(O_COPY); i->a = dst; i->b = src; i->n = n; } }
void emit_zero(int dst, i64 n) { if (n) { Ins *i = emit(O_ZERO); i->a = dst; i->n = n; } }
int emit_call(const char *name, int ret, int nargs, const int *args) {
    int d = ret ? reg(ret) : -1, *a = mem(sizeof *a * (size_t)(nargs + 1));
    if (nargs) memcpy(a, args, sizeof *a * (size_t)nargs);
    Ins *i = emit(O_CALL);
    i->name = name; i->d = d; i->reg = (u8)ret; i->args = a; i->nargs = nargs;
    return d;
}
void op_label(Op op, int label) { emit(op)->a = label; }

// Writes the module as LLVM assembly text, which clang optimises and links.
#include "emp.h"

static const char *TY[] = {"void", "i32", "i64", "float", "double", "ptr"};
static const char *MT[] = {"i8", "i16", "i32", "i64", "float", "double", "ptr"};
static const char *IOP[] = {"add", "sub", "mul", "sdiv", "udiv", "srem", "urem", "and", "or", "xor", "shl", "ashr", "lshr", "eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
static const char *FOP[] = {"fadd", "fsub", "fmul", "fdiv", "fdiv", "frem", "frem", "", "", "", "", "", "", "oeq", "une", "olt", "ole", "ogt", "oge", "olt", "ole", "ogt", "oge"};
const char *llvm_attr = "";
static Buf *o;
static Func *f;
static int ids;
typedef struct { u8 op; int label, id; bool other; } Open;
static VEC(Open) open_;

static void bits(double d, const char *end) { u64 u; memcpy(&u, &d, 8); put(o, "0x%016llX%s", (unsigned long long)u, end); }
static int narrow(Slot *s) { return s->size == 1 ? 8 : s->size == 2 ? 16 : 0; }
static const char *slot_type(Slot *s) { return s->reg == R_NONE ? fmt("[%d x i8]", s->size) : narrow(s) ? fmt("i%d", narrow(s)) : TY[s->reg]; }
static Open *target(int label) { int i = open_.n - 1; while (open_.at[i].op == O_IF || open_.at[i].label != label) --i; return &open_.at[i]; }
static void goto_(int label) { Open *t = target(label); put(o, "%%%s%d", t->op == O_LOOP ? "loop" : "end", t->id); }

static void code(Code *c) {
    for (int k = 0; k < c->n; ++k) {
        Ins *i = &c->at[k];
        bool fl = i->reg == R_F32 || i->reg == R_F64;
        switch ((Op)i->op) {
        case O_SUB: code(i->code); break;
        case O_INT: put(o, "  %%r%d = add %s 0, %lld\n", i->d, TY[i->reg], i->reg == R_I32 ? (long long)(int32_t)i->n : (long long)i->n); break;
        case O_FLOAT: put(o, "  %%r%d = fadd %s -0.0, ", i->d, TY[i->reg]); bits(i->reg == R_F32 ? (double)(float)i->f : i->f, "\n"); break;
        case O_SLOT: put(o, "  %%r%d = getelementptr i8, ptr %%s%d, i64 0\n", i->d, i->a); break;
        case O_DATA: put(o, "  %%r%d = getelementptr i8, ptr @d%d, i64 0\n", i->d, i->a); break;
        case O_FNPTR: put(o, "  %%r%d = getelementptr i8, ptr @\"%s\", i64 0\n", i->d, i->name); break;
        case O_LOAD: case O_STORE: {
            const char *at = fmt("%%r%d", i->a);
            if (i->n) { int t = ++ids; put(o, "  %%t%d = getelementptr i8, ptr %%r%d, i64 %lld\n", t, i->a, (long long)i->n); at = fmt("%%t%d", t); }
            bool small = i->mem == M_8 || i->mem == M_16;
            int t = ++ids;
            if (i->op == O_LOAD) {
                if (small) put(o, "  %%t%d = load %s, ptr %s\n  %%r%d = %s %s %%t%d to i32\n", t, MT[i->mem], at, i->d, i->sign ? "sext" : "zext", MT[i->mem], t);
                else put(o, "  %%r%d = load %s, ptr %s\n", i->d, MT[i->mem], at);
            } else if (small) put(o, "  %%t%d = trunc i32 %%r%d to %s\n  store %s %%t%d, ptr %s\n", t, i->b, MT[i->mem], MT[i->mem], t, at);
            else put(o, "  store %s %%r%d, ptr %s\n", MT[i->mem], i->b, at);
            break;
        }
        case O_GET: {
            Slot *s = &f->slots.at[i->a];
            int t = ++ids;
            if (narrow(s)) put(o, "  %%t%d = load %s, ptr %%s%d\n  %%r%d = %s %s %%t%d to i32\n", t, slot_type(s), i->a, i->d, s->sign ? "sext" : "zext", slot_type(s), t);
            else put(o, "  %%r%d = load %s, ptr %%s%d\n", i->d, TY[s->reg], i->a);
            break;
        }
        case O_SET: {
            Slot *s = &f->slots.at[i->a];
            int t = ++ids;
            if (narrow(s)) put(o, "  %%t%d = trunc i32 %%r%d to %s\n  store %s %%t%d, ptr %%s%d\n", t, i->b, slot_type(s), slot_type(s), t, i->a);
            else put(o, "  store %s %%r%d, ptr %%s%d\n", TY[s->reg], i->b, i->a);
            break;
        }
        case O_BIN:
            if (i->reg == R_PTR) put(o, "  %%r%d = getelementptr i8, ptr %%r%d, i64 %%r%d\n", i->d, i->a, i->b);
            else put(o, "  %%r%d = %s %s %%r%d, %%r%d\n", i->d, fl ? fmt("%s%s", FOP[i->sub], f->relaxed ? " reassoc nsz arcp contract" : "") : IOP[i->sub], TY[i->reg], i->a, i->b);
            break;
        case O_CMP: {
            int t = ++ids;
            put(o, "  %%t%d = %s %s %s %%r%d, %%r%d\n  %%r%d = zext i1 %%t%d to i32\n", t, fl ? "fcmp" : "icmp", fl ? FOP[i->sub] : IOP[i->sub], TY[i->reg], i->a, i->b, i->d, t);
            break;
        }
        case O_CONV: {
            const char *from = TY[f->regs.at[i->a]], *to = TY[i->reg];
            static const char *NAME[] = {"zext", "sext", "trunc", "sitofp", "uitofp", "fptosi", "fptoui", "fpext", "fptrunc", 0, 0, 0, "ptrtoint", "inttoptr"};
            if (i->sub == C_NEG) put(o, "  %%r%d = fneg %s %%r%d\n", i->d, to, i->a);
            else put(o, "  %%r%d = %s %s %%r%d to %s\n", i->d, NAME[i->sub], from, i->a, to);
            break;
        }
        case O_CALL: case O_CALLPTR:
            put(o, "  ");
            if (i->d >= 0) put(o, "%%r%d = ", i->d);
            put(o, "call %s ", TY[i->reg]);
            if (i->op == O_CALL) put(o, "@\"%s\"(", i->name); else put(o, "%%r%d(", i->a);
            for (int a = 0; a < i->nargs; ++a) put(o, "%s%s %%r%d", a ? ", " : "", TY[f->regs.at[i->args[a]]], i->args[a]);
            put(o, ")\n");
            break;
        case O_COPY: put(o, "  call void @llvm.memmove.p0.p0.i64(ptr %%r%d, ptr %%r%d, i64 %lld, i1 false)\n", i->a, i->b, (long long)i->n); break;
        case O_ZERO: put(o, "  call void @llvm.memset.p0.i64(ptr %%r%d, i8 0, i64 %lld, i1 false)\n", i->a, (long long)i->n); break;
        case O_BLOCK: push(&open_, ((Open){O_BLOCK, i->a, ++ids, false})); break;
        case O_LOOP: { int id = ++ids; push(&open_, ((Open){O_LOOP, i->a, id, false})); put(o, "  br label %%loop%d\nloop%d:\n", id, id); break; }
        case O_IF: {
            int id = ++ids;
            push(&open_, ((Open){O_IF, 0, id, false}));
            put(o, "  %%c%d = icmp ne i32 %%r%d, 0\n  br i1 %%c%d, label %%then%d, label %%else%d\nthen%d:\n", id, i->a, id, id, id, id);
            break;
        }
        case O_ELSE: last(&open_).other = true; put(o, "  br label %%end%d\nelse%d:\n", last(&open_).id, last(&open_).id); break;
        case O_END: {
            Open w = last(&open_);
            --open_.n;
            if (w.op == O_LOOP) break;
            put(o, "  br label %%end%d\n", w.id);
            if (w.op == O_IF && !w.other) put(o, "else%d:\n  br label %%end%d\n", w.id, w.id);
            put(o, "end%d:\n", w.id);
            break;
        }
        case O_BR: put(o, "  br label "); goto_(i->a); put(o, "\ndead%d:\n", ++ids); break;
        case O_BRIF: {
            int id = ++ids;
            put(o, "  %%c%d = icmp ne i32 %%r%d, 0\n  br i1 %%c%d, label ", id, i->b, id);
            goto_(i->a);
            put(o, ", label %%go%d\ngo%d:\n", id, id);
            break;
        }
        case O_RET:
            if (i->a < 0) put(o, "  ret void\ndead%d:\n", ++ids);
            else put(o, "  ret %s %%r%d\ndead%d:\n", TY[f->ret], i->a, ++ids);
            break;
        case O_TRAP: put(o, "  unreachable\ndead%d:\n", ++ids); break;
        }
    }
}

// Runtime functions are declared the first time something calls them.
static VEC(const char *) known;
static void declare(Code *c) {
    for (int k = 0; k < c->n; ++k) {
        Ins *i = &c->at[k];
        if (i->op == O_SUB) declare(i->code);
        if (i->op != O_CALL) continue;
        bool seen = false;
        for (int j = 0; j < known.n && !seen; ++j) seen = !strcmp(known.at[j], i->name);
        if (seen) continue;
        push(&known, i->name);
        put(o, "declare %s @\"%s\"(", TY[i->reg], i->name);
        for (int a = 0; a < i->nargs; ++a) put(o, "%s%s", a ? ", " : "", TY[f->regs.at[i->args[a]]]);
        bool stop = !strcmp(i->name, "emp_panic") || !strcmp(i->name, "emp_out_of_range");
        put(o, ")%s\n", stop ? " noreturn cold" : "");
    }
}
void emit_llvm(Buf *out) {
    o = out;
    put(o, "declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1)\ndeclare void @llvm.memset.p0.i64(ptr, i8, i64, i1)\n");
    for (int i = 0; i < module.data.n; ++i) {
        Buf *d = &module.data.at[i];
        put(o, "@d%d = private unnamed_addr constant [%zu x i8] c\"", i, d->n);
        for (size_t k = 0; k < d->n; ++k) {
            u8 c = (u8)d->at[k];
            if (c < 32 || c > 126 || c == '"' || c == '\\') put(o, "\\%02X", c); else put(o, "%c", c);
        }
        put(o, "\"\n");
    }
    for (int i = 0; i < module.funcs.n; ++i) if (!module.funcs.at[i]->external) push(&known, module.funcs.at[i]->name);
    for (int i = 0; i < module.funcs.n; ++i) if (!(f = module.funcs.at[i])->external) declare(f->code);
    for (int i = 0; i < module.funcs.n; ++i) {
        f = module.funcs.at[i];
        if (f->external) continue;
        put(o, "\ndefine %s%s @\"%s\"(", f->exported ? "" : "internal ", TY[f->ret], f->name);
        for (int a = 0, n = 0; a < f->nparams; ++a) if (f->params[a]) put(o, "%s%s %%r%d", n++ ? ", " : "", TY[f->params[a]], a);
        put(o, ") nounwind %s{\n", llvm_attr);
        for (int s = 0; s < f->slots.n; ++s) if (f->slots.at[s].size || f->slots.at[s].reg) put(o, "  %%s%d = alloca %s, align %d\n", s, slot_type(&f->slots.at[s]), f->slots.at[s].align);
        else put(o, "  %%s%d = alloca i8\n", s);
        code(f->code);
        put(o, "  unreachable\n}\n");
    }
}

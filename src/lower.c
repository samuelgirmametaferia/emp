// Checks a function and generates its code in one pass over the syntax tree.
#include "lower.h"

typedef struct { Type *t; int r; Var *tmp; Loans loans; } Val;     // r: the value, or its address when it needs memory
enum { OWN, VIA_SHARED, VIA_MUT, VIA_ALIAS, VIA_ALIAS_MUT, VIA_RAW };
typedef struct {
    Type *t; Var *v;
    int slot, addr; i64 off;            // a slot, or an address and an offset
    const char *path[4]; int npath;
    u8 via; bool heap;                  // reached through a reference; inside a list or box
    Loans target;                       // where the data lives, when reached through a reference
} Place;

static Val rvalue(Node *e, Type *want);
static Place place(Node *e);
static void statements(Nodes *list);
static void statement(Node *n);
static Val control(Node *e, Type *want, bool value);
static Inst *instantiate(Node *fn, Env *env, Pos p);
static Val call(Inst *in, Val *args, int n, Pos p);
static Val invoke(Node *fn, Env *env, Nodes *more, Nodes *targs, Val *self, Nodes *args, Type *want, Pos p);
static const char *glue(const char *what, Type *t);

// ---- registers and memory ---------------------------------------------------------------
static int regof(Type *t) {
    switch (t->k) {
    case K_FLOAT: return t->bits == 32 ? R_F32 : R_F64;
    case K_INT: return t->bits > 32 ? R_I64 : R_I32;
    case K_BOOL: case K_CHAR: return R_I32;
    case K_REF: case K_HEAP: case K_PTR: case K_FN: return R_PTR;
    default: return R_NONE;
    }
}
static Mem memof(Type *t) {
    layout(t);
    if (t->k == K_FLOAT) return t->bits == 32 ? M_F32 : M_F64;
    if (regof(t) == R_PTR) return M_PTR;
    return t->size == 1 ? M_8 : t->size == 2 ? M_16 : t->size == 4 ? M_32 : M_64;
}
static int load(Type *t, int ptr, i64 off) { return scalar(t) ? emit_load(memof(t), t->sign, ptr, off) : emit_offset(ptr, off); }
static void give_storage(Var *v) {
    layout(v->t);
    if (v->ptr < 0 && v->slot < 0) { v->slot = new_slot(v->t->size, v->t->align, regof(v->t)); F->f->slots.at[v->slot].sign = v->t->sign; }
}
static int var_addr(Var *v) { give_storage(v); return v->ptr >= 0 ? v->ptr : slot_addr(v->slot); }
static int var_load(Var *v) {
    give_storage(v);
    if (!scalar(v->t)) return var_addr(v);
    if (v->ptr >= 0) return load(v->t, v->ptr, 0);
    int d = reg(regof(v->t));
    Ins *i = emit(O_GET);
    i->d = d; i->a = v->slot;
    return d;
}
static void slot_set(int slot, int r) { Ins *i = emit(O_SET); i->a = slot; i->b = r; }
static int slot_get(int slot) { int d = reg(F->f->slots.at[slot].reg); Ins *i = emit(O_GET); i->d = d; i->a = slot; return d; }
static void given_away(Val *v, Pos p) { if (v->tmp) end_life(v->tmp, MOVED, p); }
static void store(Type *t, int ptr, i64 off, Val v) {
    if (scalar(t)) emit_store(memof(t), ptr, off, v.r);
    else { layout(t); emit_copy(emit_offset(ptr, off), v.r, t->size); }
}
static void var_store(Var *v, Val x) {
    give_storage(v);
    if (scalar(v->t) && v->ptr < 0) slot_set(v->slot, x.r);
    else store(v->t, var_addr(v), 0, x);
}
static int const_text(const char *s, int n) { int d = reg(R_PTR); int data = add_data(s, (size_t)n); Ins *i = emit(O_DATA); i->d = d; i->a = data; return d; }
static int i64_of(Val v) {
    if (regof(v.t) == R_I64) return v.r;
    int d = reg(R_I64);
    Ins *i = emit(O_CONV);
    i->sub = v.t->sign ? C_SEXT : C_ZEXT; i->reg = R_I64; i->d = d; i->a = v.r;
    return d;
}
static int conv(Conv c, int type, int a) { int d = reg(type); Ins *i = emit(O_CONV); i->sub = c; i->reg = (u8)type; i->d = d; i->a = a; return d; }
static int lit(i64 n) { return emit_int(R_I64, n); }
static int truth(int n) { return emit_int(R_I32, n); }
static int not(int r) { return emit_bin(B_XOR, R_I32, false, r, truth(1)); }
static void begin_if(int c) { emit(O_IF)->a = c; }
static void begin_else(void) { emit(O_ELSE); }
static void end_if(void) { emit(O_END); }
static void brif(int c, int label) { Ins *i = emit(O_BRIF); i->a = label; i->b = c; }

static Val nothing(void) { return (Val){.t = t_void, .r = -1}; }
static Val temp(Type *t, Pos p) {               // an owned value waiting to be used
    Var *v = new_temp(t, p);
    give_storage(v);
    return (Val){t, scalar(t) ? -1 : var_addr(v), v, {0}};
}
static Val keep(Val v, Pos p) {                 // makes sure a value has an owner that ends it
    if (v.tmp || v.t == t_void || v.t == t_never || v.t == t_nen) return v;
    Var *t = new_temp(v.t, p);
    var_store(t, v);
    t->s.loans = v.loans;
    v.tmp = t;
    if (!scalar(v.t)) v.r = var_addr(t);
    return v;
}

static void crash(Pos p, const char *message) {
    int line = 1;
    for (int i = 0; p.file && i < p.at && p.file->text[i]; ++i) line += p.file->text[i] == '\n';
    const char *s = fmt("%s:%d: %s", p.file ? p.file->name : "?", line, message);
    emit_call("emp_panic", 0, 2, (int[]){const_text(s, (int)strlen(s)), lit((i64)strlen(s))});
    emit(O_TRAP);
}
static bool unchecked(void) { return F->inst && F->inst->fast; }
static void crash_if(int c, Pos p, const char *message) { if (unchecked()) return; begin_if(c); crash(p, message); end_if(); }

// ---- counted loops in generated helpers -------------------------------------------------
typedef struct { int slot, out, head; } Each;
static int each(Each *e, int count) {
    e->slot = new_slot(8, 8, R_I64);
    slot_set(e->slot, lit(0));
    op_label(O_BLOCK, e->out = new_label());
    op_label(O_LOOP, e->head = new_label());
    int i = slot_get(e->slot);
    brif(emit_cmp(B_UGE, i, count), e->out);
    return i;
}
static void each_end(Each *e) {
    slot_set(e->slot, emit_bin(B_ADD, R_I64, false, slot_get(e->slot), lit(1)));
    op_label(O_BR, e->head);
    emit(O_END);
    emit(O_END);
}
static int element(Type *el, int base, int i) { layout(el); return emit_bin(B_ADD, R_PTR, false, base, emit_bin(B_MUL, R_I64, false, i, lit(el->size))); }

// ---- helpers generated for each type: drop, clone, equality, printing --------------------
static void emit_drop(Type *t, int ptr) { if (owns(t)) emit_call(glue("drop", t), 0, 1, &ptr); }
static void emit_clone(Type *t, int to, int from) {
    layout(t);
    if (owns(t)) emit_call(glue("clone", t), 0, 2, (int[]){to, from});
    else if (scalar(t)) emit_store(memof(t), to, 0, load(t, from, 0));
    else emit_copy(to, from, t->size);
}
static int payload(Type *opt) { layout(opt); return opt->align; }
static void say(const char *s) { emit_call("emp_text", 0, 2, (int[]){const_text(s, (int)strlen(s)), lit((i64)strlen(s))}); }

static void make_drop(Type *t, int p) {
    Env *env = 0;
    Node *hook = find_hook(t, &env);
    if (hook) {
        static VEC(Node *) made;
        Node *fn = 0;
        for (int i = 0; i < made.n; ++i) if (made.at[i]->b == hook) fn = made.at[i];
        if (!fn) {
            Node *self = mem(sizeof *self), *ty = mem(sizeof *ty), *who = mem(sizeof *who);
            *who = (Node){.k = TY_NAME, .p = hook->p, .s = I("Self")};
            *ty = (Node){.k = TY_REF, .p = hook->p, .flag = F_MUT, .a = who};
            *self = (Node){.k = D_PARAM, .p = hook->p, .s = I("self"), .type = ty};
            fn = mem(sizeof *fn);
            *fn = (Node){.k = D_FN, .p = hook->p, .s = I("destructor"), .b = hook, .type = mem(sizeof(Node))};
            fn->type->k = TY_VOID;
            push(&fn->params, self);
            push(&made, fn);
        }
        Inst *in = instantiate(fn, env, hook->p);
        emit_call(in->f->name, 0, 1, &p);
    }
    layout(t);
    switch (t->k) {
    case K_LIST: {
        int buf = emit_load(M_PTR, false, p, 0);
        if (owns(t->el)) { Each e; int i = each(&e, emit_load(M_64, false, p, 8)); emit_drop(t->el, element(t->el, buf, i)); each_end(&e); }
        emit_call("emp_free", 0, 1, &buf);
        break;
    }
    case K_HEAP: {
        int box = emit_load(M_PTR, false, p, 0);
        if (owns(t->el)) { begin_if(emit_cmp(B_NE, conv(C_PTR2INT, R_I64, box), lit(0))); emit_drop(t->el, box); end_if(); }
        emit_call("emp_free", 0, 1, &box);
        break;
    }
    case K_OPT: begin_if(emit_load(M_8, false, p, 0)); emit_drop(t->el, emit_offset(p, payload(t))); end_if(); break;
    case K_ARRAY: { Each e; int i = each(&e, lit(t->n)); emit_drop(t->el, element(t->el, p, i)); each_end(&e); break; }
    case K_STRUCT: case K_TUPLE: case K_CLOSURE:
        for (int i = t->nfields - 1; i >= 0; --i) if (owns(t->fields[i].t)) emit_drop(t->fields[i].t, emit_offset(p, t->fields[i].off));
        break;
    case K_ENUM: {
        int tag = emit_load(M_32, false, p, 0);
        for (int v = 0; v < t->nvariants; ++v) {
            bool any = false;
            for (int i = 0; i < t->variants[v].n; ++i) any |= owns(t->variants[v].fields[i].t);
            if (!any) continue;
            begin_if(emit_cmp(B_EQ, tag, truth(v)));
            for (int i = 0; i < t->variants[v].n; ++i) if (owns(t->variants[v].fields[i].t)) emit_drop(t->variants[v].fields[i].t, emit_offset(p, t->variants[v].fields[i].off));
            end_if();
        }
        break;
    }
    default: break;
    }
}
static void make_clone(Type *t, int to, int from) {
    layout(t);
    switch (t->k) {
    case K_LIST: {
        layout(t->el);
        int buf = emit_load(M_PTR, false, from, 0), len = emit_load(M_64, false, from, 8);
        int bytes = emit_bin(B_MUL, R_I64, false, len, lit(t->el->size));
        int fresh = emit_call("emp_alloc", R_PTR, 1, &bytes);
        if (owns(t->el)) { Each e; int i = each(&e, len); emit_clone(t->el, element(t->el, fresh, i), element(t->el, buf, i)); each_end(&e); }
        else emit_call("emp_copy", 0, 3, (int[]){fresh, buf, bytes});
        emit_store(M_PTR, to, 0, fresh);
        emit_store(M_64, to, 8, len);
        emit_store(M_64, to, 16, len);
        break;
    }
    case K_HEAP: {
        layout(t->el);
        int n = lit(t->el->size), box = emit_call("emp_alloc", R_PTR, 1, &n);
        emit_clone(t->el, box, emit_load(M_PTR, false, from, 0));
        emit_store(M_PTR, to, 0, box);
        break;
    }
    case K_OPT: {
        int tag = emit_load(M_8, false, from, 0);
        emit_store(M_8, to, 0, tag);
        begin_if(tag); emit_clone(t->el, emit_offset(to, payload(t)), emit_offset(from, payload(t))); end_if();
        break;
    }
    case K_ARRAY: { Each e; int i = each(&e, lit(t->n)); emit_clone(t->el, element(t->el, to, i), element(t->el, from, i)); each_end(&e); break; }
    case K_STRUCT: case K_TUPLE: case K_CLOSURE:
        for (int i = 0; i < t->nfields; ++i) emit_clone(t->fields[i].t, emit_offset(to, t->fields[i].off), emit_offset(from, t->fields[i].off));
        break;
    case K_ENUM: {
        int tag = emit_load(M_32, false, from, 0);
        emit_store(M_32, to, 0, tag);
        for (int v = 0; v < t->nvariants; ++v) {
            if (!t->variants[v].n) continue;
            begin_if(emit_cmp(B_EQ, tag, truth(v)));
            for (int i = 0; i < t->variants[v].n; ++i) { Field *f = &t->variants[v].fields[i]; emit_clone(f->t, emit_offset(to, f->off), emit_offset(from, f->off)); }
            end_if();
        }
        break;
    }
    default: break;
    }
}
static int equal(Type *t, int a, int b, Pos p);
static int emit_equal(Type *t, int a, int b) {      // a and b are addresses
    if (scalar(t) && t->k != K_REF && t->k != K_HEAP) return equal(t, load(t, a, 0), load(t, b, 0), (Pos){0});
    return emit_call(glue("equal", t), R_I32, 2, (int[]){a, b});
}
static int equal(Type *t, int a, int b, Pos p) {    // scalars by value, others by address
    if (t->k == K_REF || t->k == K_HEAP) return emit_equal(t->el, a, b);
    if (t->k == K_PTR) { a = conv(C_PTR2INT, R_I64, a); b = conv(C_PTR2INT, R_I64, b); }
    if (scalar(t) && t->k != K_FN) return emit_cmp(B_EQ, a, b);
    if (t->k == K_CLOSURE || t->k == K_FN) fail("E420", p, "functions cannot be compared");
    return emit_equal(t, a, b);
}
static void answer(int r) { Ins *i = emit(O_RET); i->a = r; }
static void make_equal(Type *t, int a, int b) {
    layout(t);
    #define DIFFER(c) do { begin_if(c); answer(truth(0)); end_if(); } while (0)
    switch (t->k) {
    case K_REF: case K_HEAP: answer(emit_equal(t->el, load(t, a, 0), load(t, b, 0))); return;
    case K_LIST: case K_SLICE: {
        int n = emit_load(M_64, false, a, 8);
        DIFFER(emit_cmp(B_NE, n, emit_load(M_64, false, b, 8)));
        int x = emit_load(M_PTR, false, a, 0), y = emit_load(M_PTR, false, b, 0);
        Each e; int i = each(&e, n);
        DIFFER(not(emit_equal(t->el, element(t->el, x, i), element(t->el, y, i))));
        each_end(&e);
        break;
    }
    case K_ARRAY: { Each e; int i = each(&e, lit(t->n)); DIFFER(not(emit_equal(t->el, element(t->el, a, i), element(t->el, b, i)))); each_end(&e); break; }
    case K_OPT: {
        int x = emit_load(M_8, false, a, 0);
        DIFFER(emit_cmp(B_NE, x, emit_load(M_8, false, b, 0)));
        begin_if(x); DIFFER(not(emit_equal(t->el, emit_offset(a, payload(t)), emit_offset(b, payload(t))))); end_if();
        break;
    }
    case K_STRUCT: case K_TUPLE:
        for (int i = 0; i < t->nfields; ++i) DIFFER(not(emit_equal(t->fields[i].t, emit_offset(a, t->fields[i].off), emit_offset(b, t->fields[i].off))));
        break;
    case K_ENUM: {
        int tag = emit_load(M_32, false, a, 0);
        DIFFER(emit_cmp(B_NE, tag, emit_load(M_32, false, b, 0)));
        for (int v = 0; v < t->nvariants; ++v) {
            if (!t->variants[v].n) continue;
            begin_if(emit_cmp(B_EQ, tag, truth(v)));
            for (int i = 0; i < t->variants[v].n; ++i) { Field *f = &t->variants[v].fields[i]; DIFFER(not(emit_equal(f->t, emit_offset(a, f->off), emit_offset(b, f->off)))); }
            end_if();
        }
        break;
    }
    default: break;
    }
    answer(truth(1));
}

static void show(Type *t, int r, bool nested);
static void show_at(Type *t, int ptr) { show(t, load(t, ptr, 0), true); }
static void make_show(Type *t, int p) {
    layout(t);
    switch (t->k) {
    case K_LIST: case K_SLICE: case K_ARRAY: {
        int n = t->k == K_ARRAY ? lit(t->n) : emit_load(M_64, false, p, 8), buf = t->k == K_ARRAY ? p : emit_load(M_PTR, false, p, 0);
        say("[");
        Each e; int i = each(&e, n);
        begin_if(emit_cmp(B_NE, i, lit(0))); say(", "); end_if();
        show_at(t->el, element(t->el, buf, i));
        each_end(&e);
        say("]");
        break;
    }
    case K_OPT: begin_if(emit_load(M_8, false, p, 0)); show_at(t->el, emit_offset(p, payload(t))); begin_else(); say("nen"); end_if(); break;
    case K_STRUCT: case K_TUPLE: {
        bool named = t->k == K_STRUCT && (t->decl->flag & F_NAMED);
        if (t->k == K_STRUCT) say(t->decl->s);
        if (t->nfields || t->k == K_TUPLE) say(named ? " { " : "(");
        for (int i = 0; i < t->nfields; ++i) {
            if (i) say(", ");
            if (named) say(fmt("%s: ", t->fields[i].name));
            show_at(t->fields[i].t, emit_offset(p, t->fields[i].off));
        }
        if (t->nfields || t->k == K_TUPLE) say(named ? " }" : ")");
        break;
    }
    case K_ENUM: {
        int tag = emit_load(M_32, false, p, 0);
        for (int v = 0; v < t->nvariants; ++v) {
            Variant *x = &t->variants[v];
            bool named = x->decl->flag & F_NAMED;
            begin_if(emit_cmp(B_EQ, tag, truth(v)));
            say(x->name);
            if (x->n) say(named ? " { " : "(");
            for (int i = 0; i < x->n; ++i) {
                if (i) say(", ");
                if (named) say(fmt("%s: ", x->fields[i].name));
                show_at(x->fields[i].t, emit_offset(p, x->fields[i].off));
            }
            if (x->n) say(named ? " }" : ")");
            end_if();
        }
        break;
    }
    default: say(fmt("<%s>", t->name));
    }
}
static void show(Type *t, int r, bool nested) {
    Method m;
    if ((t->k == K_STRUCT || t->k == K_ENUM) && bound_to(t, I("Display"), 0) && find_method(t, I("show"), &m)) {
        Inst *in = instantiate(m.fn, m.env, m.fn->p);
        if (in->ret != t_str) fail("E203", m.fn->p, "show returns string, not %s", in->ret->name);
        int s = slot_addr(new_slot(24, 8, R_NONE));
        emit_call(in->f->name, 0, 2, (int[]){s, r});
        emit_call("emp_text", 0, 2, (int[]){emit_load(M_PTR, false, s, 0), emit_load(M_64, false, s, 8)});
        emit_drop(t_str, s);
        return;
    }
    switch (t->k) {
    case K_VOID: say("_"); return;
    case K_REF: case K_HEAP: show(t->el, load(t->el, r, 0), nested); return;
    case K_BOOL: begin_if(r); say("true"); begin_else(); say("false"); end_if(); return;
    case K_CHAR: emit_call(nested ? "emp_quoted_char" : "emp_char", 0, 1, &r); return;
    case K_INT: { int wide = i64_of((Val){.t = t, .r = r}); emit_call(t->sign ? "emp_int" : "emp_uint", 0, 1, &wide); return; }
    case K_FLOAT: { int wide = t->bits == 32 ? conv(C_FEXT, R_F64, r) : r; emit_call("emp_float", 0, 1, &wide); return; }
    case K_LIST: case K_SLICE:
        if (t->el != t_char) break;
        emit_call(nested ? "emp_quoted" : "emp_text", 0, 2, (int[]){emit_load(M_PTR, false, r, 0), emit_load(M_64, false, r, 8)});
        return;
    case K_ARRAY:
        if (t->el != t_char) break;
        emit_call(nested ? "emp_quoted" : "emp_text", 0, 2, (int[]){r, lit(t->n)});
        return;
    default: break;
    }
    emit_call(glue("show", t), 0, 1, &r);
}

static Fn *enter(Func *f) {
    Fn *n = mem(sizeof *n);
    n->up = F;
    n->f = f;
    n->out = f->code;
    n->trusted = true;
    return F = n;
}
static void param(Func *f, int type) {
    u8 *p = mem((size_t)f->nparams + 1);
    if (f->nparams) memcpy(p, f->params, (size_t)f->nparams);
    p[f->nparams++] = (u8)type;
    f->params = p;
    reg(type);
}
static const char *glue(const char *what, Type *t) {
    static struct { const char *key, *name; } made[4096];
    const char *key = fmt("%s %s", what, t->name);
    key = intern(key, strlen(key));
    size_t h = ((size_t)key >> 4) * 2654435761u % 4096;
    while (made[h].key && made[h].key != key) h = (h + 1) % 4096;
    if (made[h].key) return made[h].name;
    static int ids;
    const char *name = fmt("emp.%s.%d", what, ++ids);
    made[h].key = key;
    made[h].name = name;
    Func *f = add_func(name);
    enter(f);
    param(f, R_PTR);
    if (what[0] == 'c' || what[0] == 'e') param(f, R_PTR);
    f->ret = what[0] == 'e' ? R_I32 : R_NONE;
    if (what[0] == 'd') make_drop(t, 0);
    if (what[0] == 'c') make_clone(t, 0, 1);
    if (what[0] == 's') make_show(t, 0);
    if (what[0] == 'e') make_equal(t, 0, 1);
    else answer(-1);
    F = F->up;
    return name;
}
void drop_var(Var *v) { if (v->t && !v->captured && owns(v->t)) emit_drop(v->t, var_addr(v)); }
void run_guard(Var *v) {
    Scope *s = push_scope(SC_GUARD, v->p);
    s->hide_after = v->order;
    statements(&v->guard->list);
    if (F->dead) fail("E081", v->p, "a clean-up block runs to its end; it cannot stop the scope a second time");
    end_scope();
}

// ---- fitting a value to the type that is wanted ------------------------------------------
_Noreturn static void mismatch(Type *have, Type *want, Pos p) {
    const char *hint = "";
    bool nums = (have->k == K_INT || have->k == K_FLOAT || have->k == K_CHAR) && (want->k == K_INT || want->k == K_FLOAT);
    if (have->strict || want->strict) hint = ". They are separate types; convert with 'as'";
    else if (nums) hint = fmt(". Write 'as %s' to convert it", want->name);
    else if (want->k == K_REF && have == want->el) hint = want->mut ? ". Write '&mut' before it" : ". Write '&' before it";
    else if (want->k == K_SLICE && (have->k == K_LIST || have->k == K_ARRAY) && have->el == want->el) hint = ". Write '&' before it to lend it";
    else if (have->k == K_REF && have->el == want) hint = ". Write '*' before it to read the value";
    else if (have->k == K_OPT && have->el == want) hint = ". Check it against nen first";
    fail(nums ? "E421" : "E100", p, "expected %s, but this is %s%s", want->name, have == t_void ? "nothing" : have->name, hint);
}
static Val opt_wrap(Val v, Type *t, Pos p) {
    Val o = temp(t, p);
    emit_store(M_8, o.r, 0, truth(v.t != t_nen));
    if (v.t != t_nen) { store(t->el, o.r, payload(t), v); given_away(&v, p); }
    o.loans = o.tmp->s.loans = v.loans;
    return o;
}
static Val slice_of(Type *t, int ptr, int len, Loans loans, Pos p) {
    Val s = temp(t, p);
    emit_store(M_PTR, s.r, 0, ptr);
    emit_store(M_64, s.r, 8, len);
    s.loans = s.tmp->s.loans = loans;
    return s;
}
static bool fits(Type *have, Type *want) {
    if (have == want || have == t_never) return true;
    if (want->k == K_OPT) return have == t_nen || fits(have, want->el);
    if (have->k == K_REF && !have->alias && want->k == K_REF && have->el != want->el && have->el->k == K_HEAP) return fits(type_ref(have->el->el, have->mut, false), want);
    if (have->k == K_REF && want->k == K_REF && have->el == want->el) return (have->mut || !want->mut) && have->alias == want->alias;
    if (have->k == K_REF && want->k == K_SLICE && (have->el->k == K_LIST || have->el->k == K_ARRAY)) return have->el->el == want->el && (have->mut || !want->mut) && !have->alias;
    if (have->k == K_SLICE && want->k == K_SLICE) return have->el == want->el && !want->mut;
    if (have->k == K_CLOSURE && want->k == K_FN && !have->nfields && have->nargs == want->nargs && have->ret == want->ret) {
        for (int i = 0; i < have->nargs; ++i) if (have->args[i] != want->args[i]) return false;
        return true;
    }
    return false;
}
static int fn_address(const char *name) { int d = reg(R_PTR); Ins *i = emit(O_FNPTR); i->d = d; i->name = name; return d; }
static const char *closure_name(Type *t);
static Val fit(Val v, Type *want, Pos p) {
    if (v.t == want || v.t == t_never || !want) return v;
    if (!fits(v.t, want)) mismatch(v.t, want, p);
    if (want->k == K_OPT) { if (v.t != t_nen) v = fit(v, want->el, p); return opt_wrap(v, want, p); }
    if (want->k == K_SLICE && v.t->k == K_REF) {
        bool list = v.t->el->k == K_LIST;
        return slice_of(want, list ? emit_load(M_PTR, false, v.r, 0) : v.r, list ? emit_load(M_64, false, v.r, 8) : lit(v.t->el->n), v.loans, p);
    }
    if (want->k == K_REF && v.t->el != want->el) return fit((Val){type_ref(v.t->el->el, v.t->mut, false), load(v.t->el, v.r, 0), 0, v.loans}, want, p);     // a box stands for its contents
    if (want->k == K_FN) return (Val){want, fn_address(closure_name(v.t)), 0, {0}};
    v.t = want;
    if (v.tmp) v.tmp->t = want;
    return v;
}

// ---- places: things that can be read, written, borrowed or moved --------------------------
static int place_ptr(Place *p) {
    if (p->addr < 0) { p->addr = p->slot >= 0 ? slot_addr(p->slot) : var_addr(p->v); p->slot = -1; }
    if (p->off) { p->addr = emit_offset(p->addr, p->off); p->off = 0; }
    return p->addr;
}
static int place_load(Place *p) {
    if (p->addr < 0 && scalar(p->t) && !p->off && p->slot >= 0) { int d = reg(regof(p->t)); Ins *i = emit(O_GET); i->d = d; i->a = p->slot; return d; }
    if (!scalar(p->t)) return place_ptr(p);
    if (p->addr < 0) place_ptr(p);
    return load(p->t, p->addr, p->off);
}
static Place var_place(Var *v) {
    if (v->t) give_storage(v);
    return (Place){.t = v->t, .v = v, .slot = v->ptr < 0 && v->t && scalar(v->t) ? v->slot : -1, .addr = v->ptr};
}
// What the references stored in this place refer to.
static Loans contents(Place *p) {
    if (p->via == OWN) return p->v->s.loans;
    Loans l = {0};
    for (int i = 0; i < p->target.n; ++i) {
        Loan x = p->target.at[i];
        if (x.freeze) continue;
        if (x.root->origin) add_loan(&l, (Loan){.root = x.root, .kind = LOAN_SHARED});
        else l = join_loans(l, x.root->s.loans);
    }
    return l;
}
static void follow(Place *p, Pos at) {          // steps through one reference or box
    Type *t = p->t;
    int ptr = place_load(p);
    if (t->k == K_REF) {
        p->target = contents(p);
        if (t->alias) p->via = t->mut && p->via != VIA_SHARED ? VIA_ALIAS_MUT : VIA_ALIAS;
        else if (!t->mut || p->via == VIA_SHARED) p->via = VIA_SHARED;
        else if (p->via == VIA_ALIAS || p->via == VIA_ALIAS_MUT) fail("E046", at, "this path goes through an alias, so an exclusive reference behind it cannot be used");
        else p->via = VIA_MUT;
        p->heap = false;
    } else if (t->k == K_PTR) {
        if (!F->unsafe && !F->trusted) fail("E410", at, "following a raw pointer needs an ffi { } block");
        p->via = VIA_RAW;
    } else p->heap = true;
    p->t = t->el;
    p->addr = ptr;
    p->off = 0;
    p->slot = -1;
}
static void see_through(Place *p, Pos at) { while (p->t->k == K_REF || p->t->k == K_HEAP) follow(p, at); }
static void step(Place *p, const char *name, Type *t, i64 off) {
    if (p->addr < 0) { p->addr = var_addr(p->v); p->slot = -1; }
    p->off += off;
    p->t = t;
    if (p->via == OWN && p->npath < 4) p->path[p->npath++] = name;
}
static Field *field_of(Type *t, const char *name) {
    layout(t);
    if (t->k == K_STRUCT || t->k == K_TUPLE)
        for (int i = 0; i < t->nfields; ++i) if (t->fields[i].name == name) return &t->fields[i];
    return 0;
}
static Place temp_place(Val v, Pos p) {
    if (v.t == t_void || v.t == t_never) fail("E100", p, "this does not produce a value");
    if (v.t == t_nen) fail("E100", p, "nen needs a type here, like ?i32");
    v = keep(v, p);
    return var_place(v.tmp);
}
static bool is_place(Node *e) {
    switch (e->k) {
    case E_NAME: return lookup(e->s);
    case E_FIELD: case E_INDEX: return (e->k != E_INDEX || e->b->k != E_RANGE);
    case E_DEREF: return true;
    default: return false;
    }
}
static int index_check(Val i, int len, Pos p) {
    int n = i64_of(i);
    if (unchecked()) return n;
    begin_if(emit_cmp(B_UGE, n, len));
    int line = 1;
    for (int k = 0; p.file && k < p.at && p.file->text[k]; ++k) line += p.file->text[k] == '\n';
    const char *where = fmt("%s:%d", p.file ? p.file->name : "?", line);
    emit_call("emp_out_of_range", 0, 4, (int[]){const_text(where, (int)strlen(where)), lit((i64)strlen(where)), n, len});
    emit(O_TRAP);
    end_if();
    return n;
}
static void list_parts(Place *p, int *buf, int *len) {      // the storage behind a list, array or view
    int at = place_ptr(p);
    if (p->t->k == K_ARRAY) { *buf = at; *len = lit(p->t->n); return; }
    *buf = emit_load(M_PTR, false, at, 0);
    *len = emit_load(M_64, false, at, 8);
}
static void into_elements(Place *p) {           // from a list, array or view to what it contains
    if (p->t->k == K_SLICE) {
        p->target = contents(p);
        p->via = !p->t->mut || p->via == VIA_SHARED ? VIA_SHARED : VIA_MUT;
        p->heap = false;
    } else if (p->t->k == K_LIST) p->heap = true;
}
// While other values are worked out, nothing may change what leads to an address already taken.
static Var *hold(Place *p, Pos at) {
    if (p->via == OWN && !p->heap) return 0;
    Var *v = new_temp(t_void, at);
    Loan l = {.root = p->v, .kind = LOAN_SHARED, .freeze = true, .npath = p->npath};
    memcpy(l.path, p->path, sizeof l.path);
    add_loan(&v->s.loans, l);
    return v;
}
static void let_go(Var *v, Pos at) { if (v) end_life(v, MOVED, at); }
// The type of a place, without generating anything.
static Type *type_of(Node *e) {
    Code *out = F->out, scratch = {0};
    Snapshot now = take_snapshot();
    F->out = &scratch;
    Type *t = place(e).t;
    F->out = out;
    restore(&now);
    return t;
}
static Place place(Node *e) {
    switch (e->k) {
    case E_NAME: {
        Var *v = lookup(e->s);
        if (!v) break;
        Place p = var_place(v);
        if (v->s.full && v->t && v->t->k == K_OPT) step(&p, I("?"), v->t->el, payload(v->t));
        return p;
    }
    case E_FIELD: {
        Place p = place(e->a);
        see_through(&p, e->p);
        Field *f = field_of(p.t, e->s);
        if (!f) {
            if (p.t->k == K_OPT) fail("E022", e->p, "this may be nen. Check it first: if (x != nen) { ... }");
            if (p.t->k == K_ENUM) fail("E202", e->p, "an enum's contents are reached with match, because it may hold another variant");
            Method m;
            if (find_method(p.t, e->s, &m)) fail("E035", e->p, "'%s' is a function of %s; call it with ()", e->s, p.t->name);
            if ((e->s == I("length") || e->s == I("size")) && p.t->name[0] == '[') fail("E212", e->p, "%s has no field '%s'. Its length is .len()", p.t->name, e->s);
            fail("E212", e->p, "%s has no field '%s'", p.t->name, e->s);
        }
        if (f->decl && !(f->decl->flag & F_PUB) && f->decl->p.file != e->p.file && e->p.file->name[0] != 't') { explain(f->decl->p, "add 'pub' here to share it"); fail("E401", e->p, "field '%s' is private to its module", e->s); }
        step(&p, f->name, f->t, f->off);
        return p;
    }
    case E_INDEX: {
        if (e->b->k == E_RANGE) break;
        Place p = place(e->a);
        see_through(&p, e->p);
        if (p.t->k != K_LIST && p.t->k != K_ARRAY && p.t->k != K_SLICE) fail("E212", e->p, "%s cannot be indexed", p.t->name);
        Var *held = e->b->k == E_INT || e->b->k == E_NAME ? 0 : hold(&p, e->p);
        Val i = rvalue(e->b, t_u64);
        let_go(held, e->p);
        if (i.t->k != K_INT) fail("E100", e->b->p, "an index is an integer, but this is %s", i.t->name);
        if (e->b->k == E_INT && p.t->k == K_ARRAY && (i64)e->b->n >= p.t->n) fail("E036", e->b->p, "index %llu is outside this array of %lld", (unsigned long long)e->b->n, (long long)p.t->n);
        check_live(p.v, e->p);
        int buf, len;
        list_parts(&p, &buf, &len);
        int n = index_check(i, len, e->p);
        into_elements(&p);
        if (p.via == OWN && p.npath < 4) p.path[p.npath++] = I("[]");
        p.t = p.t->el;
        p.addr = element(p.t, buf, n);
        p.off = 0;
        p.slot = -1;
        return p;
    }
    case E_DEREF: {
        Place p = place(e->a);
        if (p.t->k != K_REF && p.t->k != K_HEAP && p.t->k != K_PTR) fail("E048", e->p, "'*' follows a reference, but this is %s", p.t->name);
        follow(&p, e->p);
        return p;
    }
    default: break;
    }
    return temp_place(rvalue(e, 0), e->p);
}

// May this place be changed from here?
static void may_write(Place *p, Pos at) {
    Var *v = p->v;
    switch (p->via) {
    case VIA_SHARED: case VIA_ALIAS:
        fail(v->name == I("self") ? "E201" : "E045", at, "%s is a read-only reference, so what it refers to cannot be changed", v->temp ? "this" : fmt("'%s'", v->name));
    case VIA_MUT: case VIA_ALIAS_MUT: case VIA_RAW: return;
    }
    if (v->temp) return;
    if (v->s.konst) { explain(v->p, "it is declared here"); fail("E030", at, "'%s' is a constant", v->name); }
    if (v->captured) fail("E031", at, "'%s' was captured to be read. Capture it with &mut to change it", v->name);
    if (v->param && !v->s.mut) { explain(v->p, "write 'mut %s' here to allow it", v->name); fail("E102", at, "parameter '%s' is read-only", v->name); }
    if (v->s.mut) return;
    if (v->scope != lexical()) {
        explain(v->p, "it belongs to an outer scope. Declare it 'lt mut %s', or write 'mut %s;' before this scope opens", v->name, v->name);
        fail("E031", at, "a child scope cannot change '%s'", v->name);
    }
}
static void use(Place *p, int how, Pos at) {
    if (how == USE_WRITE || how == USE_MUT) may_write(p, at);
    if (p->v->once && how != USE_WRITE) { p->v->s.used = true; p->v->s.where = at; }
    int on = how;                       // what this does to the variable the path starts from
    if (p->via == VIA_SHARED || p->via >= VIA_ALIAS) on = USE_READ;
    check_use(p->v, p->path, p->npath, on, at);
}
static Val borrow(Place p, int kind, Pos at) {      // LOAN_SHARED, LOAN_MUT or LOAN_ALIAS (mutable aliases pass LOAN_ALIAS + 1)
    bool alias = kind >= LOAN_ALIAS, mut = kind == LOAN_MUT || kind > LOAN_ALIAS;
    Val r = {.t = type_ref(p.t, mut, alias)};
    if (alias) {
        if (p.heap) fail("E080", at, "list elements and boxed values can move, so an alias cannot point at them");
        for (int i = 0; i < p.npath; ++i) if (p.path[i] == I("?")) fail("E080", at, "a voidable value can become nen, so an alias cannot point inside it");
        if (p.via == VIA_SHARED || p.via == VIA_MUT) fail("E080", at, "an alias is made from the variable itself, not through a reference");
        if (mut && p.via == VIA_ALIAS) may_write(&p, at);
        if (mut && p.via == OWN && !p.v->s.mut && !p.v->temp) { explain(p.v->p, "write 'lt mut %s' here", p.v->name); fail("E045", at, "a mutable alias needs a variable declared 'mut'"); }
        if (p.via == OWN) { check_use(p.v, p.path, p.npath, USE_ALIAS, at); add_loan(&r.loans, (Loan){.root = p.v, .kind = LOAN_ALIAS}); }
        else for (int i = 0; i < p.target.n; ++i) add_loan(&r.loans, p.target.at[i]);
        r.r = place_ptr(&p);
        return r;
    }
    if (p.via >= VIA_ALIAS && p.via != VIA_RAW) fail("E046", at, "an ordinary reference cannot be made through an alias, which others may be changing");
    use(&p, mut ? USE_MUT : USE_SHARE, at);
    if (p.via == OWN) {
        Loan l = {.root = p.v, .kind = (u8)kind, .npath = p.npath};
        memcpy(l.path, p.path, sizeof l.path);
        add_loan(&r.loans, l);
        if (holds_ref(p.t)) for (int i = 0; i < p.v->s.loans.n; ++i) { Loan x = p.v->s.loans.at[i]; if (x.root != p.v) add_loan(&r.loans, x); }
    } else {
        for (int i = 0; i < p.target.n; ++i) { Loan x = p.target.at[i]; if (!mut) x.kind = LOAN_SHARED; add_loan(&r.loans, x); }
        if (p.via == VIA_MUT) add_loan(&r.loans, (Loan){.root = p.v, .kind = (u8)kind, .freeze = true});
    }
    r.r = place_ptr(&p);
    return r;
}
static Val copy_out(Place p, Pos at) {
    if (p.t->k == K_REF && p.t->mut && !p.t->alias) {       // using an exclusive reference lends it on
        Place q = p;
        Loans held = contents(&p);
        use(&p, USE_READ, at);
        follow(&q, at);
        if (q.via == VIA_SHARED) fail("E045", at, "this exclusive reference is behind a read-only one");
        check_use(p.v, p.path, p.npath, USE_MUT, at);
        Val r = {.t = p.t, .r = q.addr, .loans = held};
        add_loan(&r.loans, (Loan){.root = p.v, .kind = LOAN_MUT, .freeze = true});
        return r;
    }
    if (p.t->k == K_SLICE && p.t->mut) {
        if (p.via == VIA_SHARED) fail("E045", at, "this exclusive view is behind a read-only reference");
        Loans held = contents(&p);
        check_use(p.v, p.path, p.npath, USE_MUT, at);
        Val v = temp(p.t, at);
        emit_copy(v.r, place_ptr(&p), 16);
        add_loan(&held, (Loan){.root = p.v, .kind = LOAN_MUT, .freeze = true});
        v.loans = v.tmp->s.loans = held;
        return v;
    }
    use(&p, USE_READ, at);
    Loans l = holds_ref(p.t) ? contents(&p) : (Loans){0};
    if (scalar(p.t) && p.t->k != K_HEAP) return (Val){p.t, place_load(&p), 0, l};
    if (!plain(p.t) && !owns(p.t)) fail("E046", at, "%s holds an exclusive reference, so it cannot be copied. Move it with '#'", p.t->name);
    if (owns(p.t) && has_hook(p.t)) {
        Method m;
        if (find_method(p.t, I("clone"), &m)) { Val self = borrow(p, LOAN_SHARED, at); return invoke(m.fn, m.env, 0, 0, &self, &(Nodes){0}, 0, at); }
        fail("E631", at, "%s has a destructor, so copying it would run the destructor twice. Move it with '#', or give it a clone function", p.t->name);
    }
    Val v = temp(p.t, at);
    if (owns(p.t)) { emit_clone(p.t, var_addr(v.tmp), place_ptr(&p)); if (scalar(p.t)) v.r = var_load(v.tmp); }
    else emit_copy(v.r, place_ptr(&p), p.t->size);
    v.loans = v.tmp->s.loans = l;
    return v;
}
static Val move_out(Place p, Pos at) {
    Var *v = p.v;
    if (p.via != OWN) fail("E092", at, "only the owner can move a value, and this is behind a reference. Copy it, or swap it out");
    if (p.npath && !(p.npath == 1 && v->s.full && p.path[0] == I("?"))) {
        if (plain(p.t)) return copy_out(p, at);
        fail("E092", at, "part of %s cannot be moved away on its own. Take it apart with match (#%s)", v->temp ? "a value" : fmt("'%s'", v->name), v->temp ? "value" : v->name);
    }
    if (v->captured) fail("E092", at, "'%s' belongs to the closure, which may run again", v->name);
    for (Scope *s = F->scope; s; s = s->up) if (s->k == SC_GUARD && v->scope && v->scope->depth < s->depth) fail("E081", at, "a clean-up block cannot move '%s' away", v->name);
    check_use(v, 0, 0, USE_MOVE, at);
    Loans l = v->s.loans;
    bool part = p.npath;
    end_life(v, MOVED, at);
    Var *t = new_temp(p.t, at);         // the value stays where it is; only its owner changes
    if (part) t->ptr = place_ptr(&p);
    else { t->slot = v->slot; t->ptr = v->ptr; }
    t->s.loans = l;
    return (Val){p.t, var_load(t), t, l};
}

// ---- numbers ----------------------------------------------------------------------------
static int wrap(Type *t, int r) {               // keeps an integer within its width
    int full = regof(t) == R_I64 ? 64 : 32;
    if (t->k != K_INT || t->bits == full) return r;
    int type = regof(t);
    if (!t->sign) return emit_bin(B_AND, type, false, r, emit_int(type, (i64)((1ull << t->bits) - 1)));
    int by = emit_int(type, full - t->bits);
    return emit_bin(B_SSHR, type, true, emit_bin(B_SHL, type, false, r, by), by);
}
static Val number(i64 n, bool negative, Type *want, Pos p) {
    while (want && want->k == K_OPT) want = want->el;
    if (want && want->k == K_FLOAT) { int d = reg(regof(want)); Ins *i = emit(O_FLOAT); i->d = d; i->reg = (u8)regof(want); i->f = negative ? -(double)(u64)n : (double)(u64)n; return (Val){want, d, 0, {0}}; }
    Type *t = want && want->k == K_INT ? want : (u64)n > 0x7FFFFFFF + (u64)negative ? t_i64 : t_i32;
    u64 u = (u64)n, top = t->sign ? (1ull << (t->bits - 1)) - 1 + negative : t->bits == 64 ? UINT64_MAX : (1ull << t->bits) - 1;
    if (negative && u && !t->sign) fail("E421", p, "%s holds no negative numbers", t->name);
    if (u > top) fail("E512", p, "this number does not fit in %s", t->name);
    return (Val){t, emit_int(regof(t), negative ? (i64)(0 - u) : n), 0, {0}};
}
static Val cast(Val v, Type *t, Pos p) {
    Type *f = v.t;
    if (f == t) return v;
    bool from_int = f->k == K_INT || f->k == K_CHAR || f->k == K_BOOL, to_int = t->k == K_INT || t->k == K_CHAR;
    if (from_int && to_int) {
        int a = regof(f), b = regof(t), r = v.r;
        if (a == R_I32 && b == R_I64) r = conv(f->sign ? C_SEXT : C_ZEXT, R_I64, r);
        if (a == R_I64 && b == R_I32) r = conv(C_TRUNC, R_I32, r);
        Type width = *t;
        width.k = K_INT;
        return (Val){t, wrap(&width, r), 0, {0}};
    }
    if (f->k == K_INT && t->k == K_FLOAT) return (Val){t, conv(f->sign ? C_S2F : C_U2F, regof(t), v.r), 0, {0}};
    if (f->k == K_FLOAT && t->k == K_FLOAT) return (Val){t, conv(t->bits > f->bits ? C_FEXT : C_FTRUNC, regof(t), v.r), 0, {0}};
    if (f->k == K_FLOAT && t->k == K_INT) {     // saturates at the ends of the range
        int wide = f->bits == 32 ? conv(C_FEXT, R_F64, v.r) : v.r;
        int lo = t->sign ? lit(t->bits == 64 ? INT64_MIN : -(1ll << (t->bits - 1))) : lit(0);
        int hi = lit(t->sign ? (i64)((1ull << (t->bits - 1)) - 1) : t->bits == 64 ? -1 : (i64)((1ull << t->bits) - 1));
        int n = emit_call(t->sign ? "emp_to_int" : "emp_to_uint", R_I64, 3, (int[]){wide, lo, hi});
        return (Val){t, regof(t) == R_I32 ? conv(C_TRUNC, R_I32, n) : n, 0, {0}};
    }
    if (f->k == K_PTR && t->k == K_PTR) { v.t = t; return v; }
    if (to_int && t->k == K_INT && f->k == K_ENUM) { layout(f); for (int i = 0; i < f->nvariants; ++i) if (f->variants[i].n) fail("E420", p, "%s holds data, so it is not just a number", f->name); return cast((Val){type_int(32, false), emit_load(M_32, false, v.r, 0), 0, {0}}, t, p); }
    if (t == t_bool && f->k == K_INT) fail("E420", p, "write '!= 0' to ask whether a number is not zero");
    fail("E420", p, "%s cannot be converted to %s with 'as'", f->name, t->name);
}

static Val text_literal(Node *e, Type *want, Pos p) {
    if (e->flag & F_FIXED) {
        Val v = temp(type_array(t_char, e->len), p);
        emit_copy(v.r, const_text(e->s, e->len), e->len);
        return v;
    }
    while (want && want->k == K_OPT) want = want->el;
    if (want == t_text) return slice_of(t_text, const_text(e->s, e->len), lit(e->len), (Loans){0}, p);
    Val v = temp(t_str, p);
    int n = lit(e->len), buf = emit_call("emp_alloc", R_PTR, 1, &n);
    if (e->len) emit_copy(buf, const_text(e->s, e->len), e->len);
    emit_store(M_PTR, v.r, 0, buf);
    emit_store(M_64, v.r, 8, n);
    emit_store(M_64, v.r, 16, n);
    return v;
}

static const struct { const char *op, *method, *contract; } overloads[] = {{"+", "add", "Add"}, {"-", "sub", "Sub"}, {"*", "mul", "Mul"}, {"/", "div", "Div"}, {"%", "rem", "Rem"}, {"<", "lt", "Ord"}, {0}};
static Val as_text(Val v, Pos p) {              // a view of any kind of text
    if (v.t == t_text) return v;
    Place at = temp_place(v, p);
    see_through(&at, p);
    if (at.t == t_text) return copy_out(at, p);
    if ((at.t->k != K_LIST && at.t->k != K_ARRAY) || at.t->el != t_char) mismatch(at.t, t_text, p);
    return fit(borrow(at, LOAN_SHARED, p), t_text, p);
}
static bool texty(Type *t) { while (t->k == K_REF) t = t->el; return (t->k == K_LIST || t->k == K_SLICE || t->k == K_ARRAY) && t->el == t_char; }
static bool literal(Node *e) { return e->k == E_INT || e->k == E_FLOAT || (e->k == E_UNARY && e->s == I("-") && literal(e->a)) || (e->k == E_BINARY && literal(e->a) && literal(e->b)); }

static Val arithmetic(const char *op, Val a, Val b, Pos p) {
    Type *t = a.t;
    char c = op[0], d = op[1];
    bool compare = !strcmp(op, "==") || !strcmp(op, "!=") || ((c == '<' || c == '>') && d != c);
    if (t->k == K_INT && b.t->k == K_INT && d && (c == '<' || c == '>') && d == c) b = cast(b, t, p);      // shift counts may have any width
    if (t != b.t) {
        if (t->k == K_REF && t->el == b.t) fail("E048", p, "the left side is a reference; write '*' to use its value");
        if (b.t->k == K_REF && b.t->el == t) fail("E048", p, "the right side is a reference; write '*' to use its value");
        if (t->strict || b.t->strict) fail("E530", p, "%s and %s are separate types, so '%s' cannot mix them", t->name, b.t->name, op);
        if (t->k == K_OPT || b.t->k == K_OPT) fail("E022", p, "one side may be nen. Check it first: if (x != nen) { ... }");
        fail((t->k == K_INT || t->k == K_FLOAT) && (b.t->k == K_INT || b.t->k == K_FLOAT) ? "E421" : "E100", p, "'%s' needs the same type on both sides, not %s and %s", op, t->name, b.t->name);
    }
    if (c == '=' || c == '!') { int r = equal(t, a.r, b.r, p); return (Val){t_bool, c == '=' ? r : not(r), 0, {0}}; }
    bool num = t->k == K_INT || t->k == K_FLOAT;
    if (!num && !(compare && (t == t_char || t == t_bool)) && !(t == t_bool && (c == '&' || c == '|' || c == '^'))) fail("E100", p, "'%s' does not work on %s", op, t->name);
    if (compare) {
        bool s = t->sign || t->k == K_FLOAT;
        Bin k = c == '<' ? (d ? (s ? B_SLE : B_ULE) : (s ? B_SLT : B_ULT)) : (d ? (s ? B_SGE : B_UGE) : (s ? B_SGT : B_UGT));
        return (Val){t_bool, emit_cmp(k, a.r, b.r), 0, {0}};
    }
    if (t->k == K_FLOAT && strchr("&|^<>", c)) fail("E100", p, "'%s' works on integers, not %s", op, t->name);
    int type = regof(t);
    if (t->k == K_FLOAT && c == '%') { int x = type == R_F32 ? conv(C_FEXT, R_F64, a.r) : a.r, y = type == R_F32 ? conv(C_FEXT, R_F64, b.r) : b.r; int r = emit_call("emp_fmod", R_F64, 2, (int[]){x, y}); return (Val){t, type == R_F32 ? conv(C_FTRUNC, R_F32, r) : r, 0, {0}}; }
    if (t->k == K_INT && (c == '/' || c == '%')) {
        crash_if(emit_cmp(B_EQ, b.r, emit_int(type, 0)), p, "divided by zero");
        if (t->sign) {                          // the lowest number divided by -1 does not fit
            int low = emit_int(type, t->bits == 64 ? INT64_MIN : -(1ll << (t->bits - 1)));
            crash_if(emit_bin(B_AND, R_I32, false, emit_cmp(B_EQ, b.r, emit_int(type, -1)), emit_cmp(B_EQ, a.r, low)), p, "this division does not fit");
        }
    }
    if (c == '<' || c == '>') crash_if(emit_cmp(B_UGE, b.r, emit_int(type, t->bits)), p, "shifted by more bits than the number has");
    Bin k = c == '+' ? B_ADD : c == '-' ? B_SUB : c == '*' ? B_MUL : c == '/' ? (t->sign || t->k == K_FLOAT ? B_SDIV : B_UDIV) : c == '%' ? (t->sign ? B_SREM : B_UREM)
        : c == '&' ? B_AND : c == '|' ? B_OR : c == '^' ? B_XOR : c == '<' ? B_SHL : t->sign ? B_SSHR : B_USHR;
    int r = emit_bin(k, type, t->sign, a.r, b.r);
    return (Val){t, strchr("+-*<", c) ? wrap(t, r) : r, 0, {0}};
}

// What a condition proves about voidable variables when it is true, or when it is false.
static void facts(Node *e, bool when, Vars *out) {
    if (e->k == E_UNARY && e->s == I("!")) facts(e->a, !when, out);
    if (e->k != E_BINARY) return;
    if (e->s == (when ? I("&&") : I("||"))) { facts(e->a, when, out); facts(e->b, when, out); }
    if (e->s == (when ? I("!=") : I("=="))) {
        Node *n = e->b->k == E_NEN ? e->a : e->a->k == E_NEN ? e->b : 0;
        Var *v = n && n->k == E_NAME ? lookup(n->s) : 0;
        if (v && v->t && v->t->k == K_OPT) push(out, v);
    }
}
static void learn(Vars *v) { for (int i = 0; i < v->n; ++i) v->at[i]->s.full = true; }
static int condition(Node *e) {
    push_scope(SC_TEMP, e->p);
    Val v = rvalue(e, t_bool);
    if (v.t != t_bool) { if (v.t->k == K_OPT) fail("E100", e->p, "a condition is true or false. Ask '!= nen'"); fail("E100", e->p, "a condition is true or false, but this is %s", v.t->name); }
    end_scope();
    return v.r;
}

static Val binary(Node *e, Type *want) {
    if (e->s == I("&&") || e->s == I("||")) {
        bool and = e->s == I("&&");
        int slot = new_slot(4, 4, R_I32);
        slot_set(slot, condition(e->a));
        Vars known = {0};
        facts(e->a, and, &known);
        Snapshot before = take_snapshot();
        begin_if(and ? slot_get(slot) : not(slot_get(slot)));
        learn(&known);
        slot_set(slot, condition(e->b));
        end_if();
        restore(&before);
        return (Val){t_bool, slot_get(slot), 0, {0}};
    }
    if ((e->a->k == E_NEN || e->b->k == E_NEN) && (e->s == I("==") || e->s == I("!="))) {
        Node *n = e->a->k == E_NEN ? e->b : e->a;
        Var *v = n->k == E_NAME ? lookup(n->s) : 0;
        bool full = v && v->s.full;
        if (full) v->s.full = false;
        Place p = place(n);
        if (full) v->s.full = true;
        see_through(&p, n->p);
        if (p.t->k != K_OPT) fail("E022", n->p, "%s is never nen", p.t->name);
        use(&p, USE_READ, n->p);
        int tag = emit_load(M_8, false, place_ptr(&p), 0);
        return (Val){t_bool, e->s == I("!=") ? tag : not(tag), 0, {0}};
    }
    if (want && want->k != K_INT && want->k != K_FLOAT) want = 0;
    if (strchr("=!<>", e->s[0]) && !(e->s[1] && e->s[1] == e->s[0] && e->s[0] != '=')) want = 0;      // comparing says nothing about the operands
    Val a, b;
    bool right_first = !want && literal(e->a) && !literal(e->b);
    #define SIDE(n, w) (is_place(n) ? ({ Place p_ = place(n); (scalar(p_.t) && p_.t->k != K_HEAP) ? copy_out(p_, (n)->p) : borrow(p_, LOAN_SHARED, (n)->p); }) : rvalue(n, w))
    if (right_first) { b = SIDE(e->b, 0); a = rvalue(e->a, b.t); }
    else { a = keep(SIDE(e->a, want), e->a->p); if (scalar(a.t)) a.r = a.tmp ? a.r : a.r; b = e->b->k == E_STR && texty(a.t) ? rvalue(e->b, t_text) : SIDE(e->b, a.t->k == K_INT || a.t->k == K_FLOAT || a.t == t_char || a.t->k == K_ENUM ? a.t : a.t->k == K_REF && a.t->el->k == K_ENUM ? a.t->el : want); }
    // Values that live in memory were borrowed above, so compare what they refer to.
    Type *x = a.t, *y = b.t;
    bool cmp = e->s == I("==") || e->s == I("!=");
    if (texty(x) && texty(y) && (cmp || e->s == I("+") || e->s == I("<") || e->s == I(">") || e->s == I("<=") || e->s == I(">="))) {
        a = as_text(a, e->a->p);
        b = as_text(b, e->b->p);
        if (cmp) return arithmetic(e->s, a, b, e->p);
        if (e->s != I("+")) {
            int r = emit_call("emp_compare", R_I32, 2, (int[]){a.r, b.r});
            Val zero = {t_i32, truth(0), 0, {0}};
            return arithmetic(e->s, (Val){t_i32, r, 0, {0}}, zero, e->p);
        }
        Val v = temp(t_str, e->p);
        emit_call("emp_join", 0, 3, (int[]){v.r, a.r, b.r});
        return v;
    }
    while (x->k == K_REF && !scalar(x->el)) x = x->el;
    while (y->k == K_REF && !scalar(y->el)) y = y->el;
    if (!cmp && (x->k == K_OPT || y->k == K_OPT)) fail("E022", x->k == K_OPT ? e->a->p : e->b->p, "this may be nen. Check it first: if (x != nen) { ... }");
    if (x->k == K_STRUCT || x->k == K_ENUM) {
        bool swap = e->s[0] == '>' , flip = e->s == I("<=") || e->s == I(">=");
        const char *op = strchr("<>", e->s[0]) ? I("<") : e->s;
        for (int i = 0; overloads[i].op; ++i) {
            Method m;
            if (strcmp(op, overloads[i].op) || !find_method(x, intern(overloads[i].method, strlen(overloads[i].method)), &m)) continue;
            Val l = keep(a.t->k == K_REF ? a : borrow(temp_place(a, e->a->p), LOAN_SHARED, e->a->p), e->p);
            Val r = b.t->k == K_REF ? b : scalar(b.t) && m.fn->params.n == 2 && m.fn->params.at[1]->type->k != TY_REF ? b : borrow(temp_place(b, e->b->p), LOAN_SHARED, e->b->p);
            if (op == I("<") && (swap ^ flip)) { Val t = l; l = r; r = t; }
            Inst *in = instantiate(m.fn, m.env, e->p);
            if (in->nparams != 2) fail("E203", m.fn->p, "'%s' takes self and one other value", m.fn->s);
            Val args[2] = {fit(l, in->params[0], e->a->p), fit(r, in->params[1], e->b->p)};
            Val v = call(in, args, 2, e->p);
            if (flip) v.r = not(v.r);
            return v;
        }
        if (!cmp) fail("E203", e->p, "%s does not define '%s'. Bind it to %s", x->name, e->s, op[0] == '+' ? "Add" : op[0] == '-' ? "Sub" : op[0] == '*' ? "Mul" : op[0] == '/' ? "Div" : op[0] == '%' ? "Rem" : "Ord");
    }
    if (cmp && x == y) {
        int l = a.r, r = b.r;
        if (scalar(x) && a.t != x) l = load(x, l, 0);
        if (scalar(y) && b.t != y) r = load(y, r, 0);
        return arithmetic(e->s, (Val){x, l, 0, {0}}, (Val){y, r, 0, {0}}, e->p);
    }
    return arithmetic(e->s, a, b, e->p);
}

// ---- building values --------------------------------------------------------------------
static bool unbound(Node *t, Env *env, Nodes *gens, Nodes *more) {
    if (!t) return false;
    for (int k = 0; k < 2; ++k) {
        Nodes *g = k ? more : gens;
        for (int i = 0; g && i < g->n; ++i) if (g->at[i]->s == t->s && (t->k == TY_NAME || t->k == E_NAME) && !env_find(env, t->s)) return true;
    }
    if (t->k < TY_NAME || t->k > TY_VOID) return false;
    if (unbound(t->a, env, gens, more) || unbound(t->b, env, gens, more)) return true;
    for (int i = 0; i < t->list.n; ++i) if (unbound(t->list.at[i], env, gens, more)) return true;
    return false;
}
static Type *built(Node *decl, Env *env, Pos p) {       // the type once its parameters are known
    Type **a = mem(sizeof *a * (size_t)(decl->args.n + 1));
    i64 *ns = mem(sizeof *ns * (size_t)(decl->args.n + 1));
    for (int i = 0; i < decl->args.n; ++i) {
        Env *e = env_find(env, decl->args.at[i]->s);
        if (!e) fail("E100", p, "cannot tell what '%s' is in %s. Give the variable a type", decl->args.at[i]->s, decl->s);
        a[i] = e->t;
        ns[i] = e->n;
    }
    return type_named(decl, a, decl->args.n, ns);
}
static Env *from_type(Type *t, Node *decl) { return t && (t->k == K_STRUCT || t->k == K_ENUM) && t->decl == decl ? t->env : 0; }
static Val part(Node *e, Node *ty, Env **env, Nodes *gens) {    // one field's value
    if (!unbound(ty, *env, gens, 0)) { Type *t = resolve(ty, *env); return keep(fit(rvalue(e, t), t, e->p), e->p); }
    Val v = rvalue(e, 0);
    if (!unify(ty, v.t, env, gens)) fail("E100", e->p, "%s does not fit here", v.t->name);
    return keep(v, e->p);
}
static Val build(Node *decl, Variant *var, int tag, Env *env, Nodes *defs, bool named, Nodes *vals, Type *want, Pos p) {
    if (!env) env = from_type(want, decl);
    Val *v = mem(sizeof *v * (size_t)(defs->n + 1));
    if (!named && vals->n != defs->n) fail("E200", p, "%s holds %d value%s, but %d given", var ? var->name : decl->s, defs->n, defs->n == 1 ? "" : "s", vals->n);
    for (int i = 0; i < vals->n; ++i) {
        int k = i;
        if (named) {
            for (k = 0; k < defs->n && defs->at[k]->s != vals->at[i]->s; ++k) {}
            if (k == defs->n) fail("E212", vals->at[i]->p, "%s has no field '%s'", decl->s, vals->at[i]->s);
            if (v[k].t) fail("E200", vals->at[i]->p, "'%s' is given twice", vals->at[i]->s);
        }
        v[k] = part(named ? vals->at[i]->a : vals->at[i], defs->at[k]->type, &env, &decl->args);
    }
    for (int k = 0; k < defs->n; ++k) if (!v[k].t) { explain(defs->at[k]->p, "it is declared here"); fail("E200", p, "field '%s' of %s has no value", defs->at[k]->s, decl->s); }
    Type *t = built(decl, env, p);
    layout(t);
    Val out = temp(t, p);
    Field *f = t->k == K_ENUM ? t->variants[tag].fields : t->fields;
    if (t->k == K_ENUM) emit_store(M_32, out.r, 0, truth(tag));
    for (int k = 0; k < defs->n; ++k) { store(f[k].t, out.r, f[k].off, v[k]); out.loans = join_loans(out.loans, v[k].loans); given_away(&v[k], p); }
    out.tmp->s.loans = out.loans;
    return out;
}
static int variant_of(Node *decl, const char *s) {
    for (int i = 0; decl && decl->k == D_ENUM && i < decl->list.n; ++i) if (decl->list.at[i]->s == s) return i;
    return -1;
}
static Val make_variant(Node *decl, int tag, Env *env, bool named, Nodes *vals, Type *want, Pos p) {
    Node *v = decl->list.at[tag];
    if (named != !!(v->flag & F_NAMED) && (v->list.n || vals->n)) fail("E200", p, "%s is written with %s", v->s, v->flag & F_NAMED ? "named fields: { ... }" : v->list.n ? "values in ( )" : "nothing after it");
    Variant x = {.name = v->s};
    while (want && want->k == K_OPT) want = want->el;
    return build(decl, &x, tag, env, &v->list, named, vals, want, p);
}
static Val list_literal(Node *e, Type *want, Pos p) {
    while (want && want->k == K_OPT) want = want->el;
    Type *el = want && (want->k == K_LIST || want->k == K_ARRAY || want->k == K_SLICE) ? want->el : 0;
    bool fixed = (e->flag & F_FIXED) || (want && want->k == K_ARRAY);
    if (e->k == E_FILL) {
        Type *t = e->type ? resolve(e->type, F->env) : 0;
        Val v = t ? (Val){0} : keep(rvalue(e->b, el), e->b->p);
        if (!t) { if (el) v = keep(fit(v, el, e->b->p), e->b->p); t = v.t; }
        else if (owns(t) && t->k != K_LIST && t->k != K_OPT) fail("E013", e->p, "%s has no empty value to fill the list with", t->name);
        else if (holds_ref(t) && t->k != K_OPT && t->k != K_LIST) fail("E013", e->p, "a reference has no empty value to fill the list with");
        if (!v.t && (t->k == K_ENUM || t->k == K_STRUCT)) fail("E013", e->p, "%s has no default value. Give one: [count; value]", t->name);
        layout(t);
        Val out;
        int buf, n;
        if (fixed) { i64 len = const_int(e->a, F->env); out = temp(type_array(t, len), p); buf = out.r; n = lit(len); }
        else {
            Val c = rvalue(e->a, t_u64);
            if (c.t->k != K_INT) fail("E100", e->a->p, "a length is an integer");
            n = i64_of(c);
            crash_if(emit_cmp(B_UGT, n, lit((1ll << 40) / (t->size ? t->size : 1))), e->a->p, "this length is negative or too large");
            int bytes = emit_bin(B_MUL, R_I64, false, n, lit(t->size));
            buf = emit_call("emp_alloc", R_PTR, 1, &bytes);
            out = temp(type_list(t), p);
            emit_store(M_PTR, out.r, 0, buf);
            emit_store(M_64, out.r, 8, n);
            emit_store(M_64, out.r, 16, n);
        }
        if (!v.t) { emit_call("emp_zero", 0, 2, (int[]){buf, emit_bin(B_MUL, R_I64, false, n, lit(t->size))}); return out; }
        if (!plain(t) && !owns(t)) fail("E046", e->p, "an exclusive reference cannot be repeated");
        int from = var_addr(v.tmp);
        Each it; int i = each(&it, n);
        emit_clone(t, element(t, buf, i), from);
        each_end(&it);
        out.loans = out.tmp->s.loans = v.loans;
        return out;
    }
    Val *v = mem(sizeof *v * (size_t)(e->list.n + 1));
    Loans loans = {0};
    for (int i = 0; i < e->list.n; ++i) {
        v[i] = rvalue(e->list.at[i], el);
        if (!el) el = v[i].t;
        if (el == t_nen || el == t_void) fail("E100", e->list.at[i]->p, "cannot tell what this list holds. Give the variable a type");
        v[i] = keep(fit(v[i], el, e->list.at[i]->p), e->list.at[i]->p);
        loans = join_loans(loans, v[i].loans);
    }
    if (!el) fail("E100", p, "cannot tell what this empty list holds. Give the variable a type, like []i32");
    layout(el);
    Val out;
    int buf;
    if (fixed) { out = temp(type_array(el, e->list.n), p); buf = out.r; }
    else {
        int n = lit(e->list.n), bytes = lit((i64)e->list.n * el->size);
        buf = emit_call("emp_alloc", R_PTR, 1, &bytes);
        out = temp(type_list(el), p);
        emit_store(M_PTR, out.r, 0, buf);
        emit_store(M_64, out.r, 8, n);
        emit_store(M_64, out.r, 16, n);
    }
    for (int i = 0; i < e->list.n; ++i) { store(el, buf, (i64)i * el->size, v[i]); given_away(&v[i], p); }
    out.loans = out.tmp->s.loans = loans;
    return out;
}
static bool has_empty(Type *t) {
    switch (t->k) {
    case K_INT: case K_FLOAT: case K_BOOL: case K_CHAR: case K_LIST: case K_OPT: return true;
    case K_ARRAY: return has_empty(t->el);
    case K_TUPLE: case K_STRUCT: layout(t); if (find_hook(t, 0)) return false; for (int i = 0; i < t->nfields; ++i) if (!has_empty(t->fields[i].t)) return false; return true;
    default: return false;
    }
}

// ---- calls ------------------------------------------------------------------------------
static Loans arg_loans(Val *v) { return v->tmp ? v->tmp->s.loans : v->loans; }
static Val call(Inst *in, Val *args, int n, Pos p) {
    if (!in->done && !in->ret) fail("E100", p, "'%s' calls itself, so its result type must be written: fn %s(...): Type", in->fn->s, in->fn->s);
    int *r = mem(sizeof *r * (size_t)(n + 2)), k = 0;
    bool ext = in->fn->flag & F_EXTERN;
    Val out = nothing();
    if (in->ret != t_void && !scalar(in->ret)) { out = temp(in->ret, p); r[k++] = out.r; }
    for (int i = 0; i < n; ++i) if (in->params[i] != t_void) r[k++] = args[i].r;
    for (int i = 0; i < n; ++i) {
        if ((in->from >> i & 1) && holds_ref(in->ret)) out.loans = join_loans(out.loans, arg_loans(&args[i]));
        given_away(&args[i], p);
    }
    int d = emit_call(ext ? in->fn->s : in->f->name, regof(in->ret), k, r);
    if (scalar(in->ret)) { out.t = in->ret; out.r = d; out = owns(in->ret) ? keep(out, p) : out; }
    if (in->ret == t_never) { emit(O_TRAP); out.t = t_never; }
    if (out.tmp) out.tmp->s.loans = out.loans;
    return out;
}
static void meets(Nodes *gens, Env **env, Pos p) {
    for (int i = 0; gens && i < gens->n; ++i) {
        Node *g = gens->at[i];
        Env *e = env_find(*env, g->s);
        if (!e || !e->t) continue;
        for (int j = 0; j < g->list.n; ++j) {
            Node *b = g->list.at[j];
            if (b->k == TY_FN) { if (!unify(b, e->t, env, gens)) fail("E203", p, "%s does not have the shape this function expects", e->t->k == K_CLOSURE ? "this closure" : e->t->name); continue; }
            Env *be = 0;
            bool yes = bound_to(e->t, b->s, &be);
            if (yes == !!(b->flag & F_STRICT)) fail("E203", p, b->flag & F_STRICT ? "%s is %s, which this function does not accept" : "%s is not bound to %s", e->t->name, b->s);
        }
    }
}
static Val argument(Node *e, Node *param, Env **env, Nodes *gens, Nodes *more) {
    Val v;
    if (!unbound(param->type, *env, gens, more)) {
        Type *t = resolve(param->type, *env);
        v = rvalue(e, t);
        v = fit(v, t, e->p);
    } else {
        v = rvalue(e, 0);
        Node *want = param->type;
        if (want->k == TY_SLICE && v.t->k == K_REF && (v.t->el->k == K_LIST || v.t->el->k == K_ARRAY)) v = fit(v, type_slice(v.t->el->el, want->flag & F_MUT), e->p);
        if (want->k == TY_REF && !(want->flag & F_MUT) && v.t->k == K_REF && v.t->mut && !v.t->alias) v = fit(v, type_ref(v.t->el, false, false), e->p);
        if (want->k == TY_SLICE && !(want->flag & F_MUT) && v.t->k == K_SLICE && v.t->mut) v = fit(v, type_slice(v.t->el, false), e->p);
        Nodes both = {0};
        for (int i = 0; gens && i < gens->n; ++i) push(&both, gens->at[i]);
        for (int i = 0; more && i < more->n; ++i) push(&both, more->at[i]);
        if (!unify(want, v.t, env, &both)) fail("E100", e->p, "%s does not fit parameter '%s'", v.t->name, param->s);
    }
    if ((param->flag & F_MOVE) && e->k == E_NAME && lookup(e->s) && !plain(v.t)) fail("E092", e->p, "this function takes ownership; write '#%s' to give it away", e->s);
    return keep(v, e->p);
}
static Val invoke(Node *fn, Env *env, Nodes *more, Nodes *targs, Val *self, Nodes *args, Type *want, Pos p) {
    int first = self ? 1 : 0, n = fn->params.n;
    if (fn->flag & F_EXTERN && !F->unsafe && !F->trusted) fail("E410", p, "'%s' is a foreign function; call it inside ffi { }", fn->s);
    if (args->n + first > n) fail("E100", p, "'%s' takes %d value%s, but %d given", fn->s, n - first, n - first == 1 ? "" : "s", args->n);
    for (int i = 0; targs && i < targs->n && i < fn->args.n; ++i) env = bind_env(env, fn->args.at[i]->s, resolve(targs->at[i], F->env));
    Val *v = mem(sizeof *v * (size_t)(n + 1));
    if (self) v[0] = keep(*self, p);
    // Bare numbers go last, because their type can follow from the other values.
    for (int late = 0; late < 2; ++late) for (int i = first; i < n; ++i) {
        Node *a = i - first < args->n ? args->at[i - first] : fn->params.at[i]->a;
        if (a ? literal(a) != late : late) continue;
        if (!a) { explain(fn->p, "it is declared here"); fail("E100", p, "'%s' needs a value for '%s'", fn->s, fn->params.at[i]->s); }
        v[i] = argument(a, fn->params.at[i], &env, &fn->args, more);
    }
    if (more) meets(more, &env, p);
    meets(&fn->args, &env, p);
    if (want && fn->type && unbound(fn->type, env, &fn->args, more)) {
        while (want->k == K_OPT && fn->type->k != TY_OPT) want = want->el;
        unify(fn->type, want, &env, &fn->args);
    }
    for (int i = 0; i < fn->args.n; ++i) if (!env_find(env, fn->args.at[i]->s)) fail("E100", p, "cannot tell what '%s' is here. Write %s::<Type>(...)", fn->args.at[i]->s, fn->s);
    return call(instantiate(fn, env, p), v, n, p);
}

// ---- lists: the few operations the library cannot write for itself ------------------------
static bool list_method(Node *e, Place *p, const char *s, Val *out, Var *held) {
    #define FREE() let_go(held, e->p)
    Type *t = p->t;
    Pos at = e->p;
    Nodes *a = &e->list;
    bool view = t->k == K_LIST || t->k == K_ARRAY || t->k == K_SLICE;
    if (!a->n) FREE();
    if (view && a->n == 0 && (s == I("len") || s == I("length") || s == I("is_empty"))) {
        use(p, USE_READ, at);
        int buf, len;
        list_parts(p, &buf, &len);
        *out = s == I("is_empty") ? (Val){t_bool, emit_cmp(B_EQ, len, lit(0)), 0, {0}} : (Val){t_u64, len, 0, {0}};
        return true;
    }
    if (view && a->n == 0 && s == I("as_ptr")) { use(p, USE_READ, at); int buf, len; list_parts(p, &buf, &len); Type *pt = resolve(&(Node){.k = TY_PTR, .a = &(Node){.k = TY_NAME, .s = I("u8")}}, 0); *out = (Val){pt, buf, 0, {0}}; return true; }
    if (view && a->n == 2 && s == I("swap")) {
        Val i = rvalue(a->at[0], t_u64), j = rvalue(a->at[1], t_u64);
        FREE();
        if (t->k == K_SLICE) { Place q = *p; into_elements(&q); may_write(&q, at); check_use(p->v, p->path, p->npath, USE_READ, at); } else use(p, USE_WRITE, at);
        int buf, len;
        list_parts(p, &buf, &len);
        int x = index_check(i, len, a->at[0]->p), y = index_check(j, len, a->at[1]->p);
        layout(t->el);
        int hold = slot_addr(new_slot(t->el->size, t->el->align, R_NONE)), l = element(t->el, buf, x), r = element(t->el, buf, y);
        begin_if(emit_cmp(B_NE, x, y)); emit_copy(hold, l, t->el->size); emit_copy(l, r, t->el->size); emit_copy(r, hold, t->el->size); end_if();
        *out = nothing();
        return true;
    }
    if (t->k != K_LIST) return false;
    layout(t->el);
    if (a->n == 1 && (s == I("append") || s == I("push"))) {
        if (t->el == t_char && a->at[0]->k != E_CHAR) {
            Val v = SIDE(a->at[0], t_text);
            if (texty(v.t)) {
                v = keep(as_text(v, a->at[0]->p), at);
                FREE();
                use(p, USE_WRITE, at);
                emit_call("emp_extend", 0, 2, (int[]){place_ptr(p), v.r});
                *out = nothing();
                return true;
            }
            Val c = keep(fit(v, t_char, a->at[0]->p), at);
            FREE();
            use(p, USE_WRITE, at);
            store(t->el, emit_call("emp_grow", R_PTR, 2, (int[]){place_ptr(p), lit(1)}), 0, c);
            *out = nothing();
            return true;
        }
        Val v = keep(fit(rvalue(a->at[0], t->el), t->el, a->at[0]->p), at);
        FREE();
        use(p, USE_WRITE, at);
        if (holds_ref(t->el)) {
            if (p->via == OWN) { check_reach(v.loans, p->v, t, at); p->v->s.loans = join_loans(p->v->s.loans, v.loans); }
            else for (int i = 0; i < p->target.n; ++i) { Var *r = p->target.at[i].root; if (p->target.at[i].freeze) continue; check_reach(v.loans, r, t, at); r->s.loans = join_loans(r->s.loans, v.loans); }
        }
        store(t->el, emit_call("emp_grow", R_PTR, 2, (int[]){place_ptr(p), lit(t->el->size)}), 0, v);
        given_away(&v, at);
        *out = nothing();
        return true;
    }
    if (a->n == 0 && s == I("pop")) {
        use(p, USE_WRITE, at);
        int l = place_ptr(p), n = emit_load(M_64, false, l, 8);
        Loans held = holds_ref(t->el) ? contents(p) : (Loans){0};
        Val v = temp(type_opt(t->el), at);
        begin_if(emit_cmp(B_EQ, n, lit(0)));
        emit_store(M_8, v.r, 0, truth(0));
        begin_else();
        int k = emit_bin(B_SUB, R_I64, false, n, lit(1));
        emit_store(M_64, l, 8, k);
        emit_store(M_8, v.r, 0, truth(1));
        emit_copy(emit_offset(v.r, payload(v.t)), element(t->el, emit_load(M_PTR, false, l, 0), k), t->el->size);
        end_if();
        v.loans = v.tmp->s.loans = held;
        *out = v;
        return true;
    }
    if (a->n == 2 && s == I("insert")) {
        Val i = rvalue(a->at[0], t_u64), v = keep(fit(rvalue(a->at[1], t->el), t->el, a->at[1]->p), at);
        FREE();
        use(p, USE_WRITE, at);
        if (holds_ref(t->el)) { if (p->via != OWN) fail("E040", at, "references are added to a list by its owner"); check_reach(v.loans, p->v, t, at); p->v->s.loans = join_loans(p->v->s.loans, v.loans); }
        int l = place_ptr(p), n = index_check(i, emit_bin(B_ADD, R_I64, false, emit_load(M_64, false, l, 8), lit(1)), a->at[0]->p);
        store(t->el, emit_call("emp_open_gap", R_PTR, 3, (int[]){l, n, lit(t->el->size)}), 0, v);
        given_away(&v, at);
        *out = nothing();
        return true;
    }
    if (a->n == 1 && s == I("remove")) {
        Val i = rvalue(a->at[0], t_u64);
        FREE();
        use(p, USE_WRITE, at);
        int l = place_ptr(p), n = index_check(i, emit_load(M_64, false, l, 8), a->at[0]->p);
        Var *v = new_temp(t->el, at);
        give_storage(v);
        emit_copy(var_addr(v), element(t->el, emit_load(M_PTR, false, l, 0), n), t->el->size);
        emit_call("emp_close_gap", 0, 3, (int[]){l, n, lit(t->el->size)});
        if (holds_ref(t->el)) v->s.loans = contents(p);
        *out = (Val){t->el, var_load(v), v, v->s.loans};
        return true;
    }
    if (a->n == 0 && s == I("clear")) {
        use(p, USE_WRITE, at);
        int l = place_ptr(p);
        emit_drop(t, l);
        emit_zero(l, 24);
        *out = nothing();
        return true;
    }
    return false;
}
static Val call_value(Type *t, int env, Loans held, Nodes *args, Pos p) {       // a closure or function value
    if (args->n != t->nargs) fail("E100", p, "this function takes %d value%s, but %d given", t->nargs, t->nargs == 1 ? "" : "s", args->n);
    int *r = mem(sizeof *r * (size_t)(args->n + 2)), k = 0;
    Val *v = mem(sizeof *v * (size_t)(args->n + 1)), out = nothing();
    for (int i = 0; i < args->n; ++i) v[i] = keep(fit(rvalue(args->at[i], t->args[i]), t->args[i], args->at[i]->p), args->at[i]->p);
    if (t->ret != t_void && !scalar(t->ret)) { out = temp(t->ret, p); r[k++] = out.r; }
    if (t->k == K_CLOSURE) r[k++] = env;
    for (int i = 0; i < args->n; ++i) { r[k++] = v[i].r; if (holds_ref(t->ret)) out.loans = join_loans(out.loans, v[i].loans); given_away(&v[i], p); }
    if (holds_ref(t->ret)) out.loans = join_loans(out.loans, held);
    int d;
    if (t->k == K_CLOSURE) d = emit_call(closure_name(t), regof(t->ret), k, r);
    else {
        d = regof(t->ret) ? reg(regof(t->ret)) : -1;
        // Function values share the closures' calling convention, with an unused environment.
        int *with = mem(sizeof *with * (size_t)(k + 2)), m = 0, start = out.tmp ? 1 : 0;
        if (start) with[m++] = r[0];
        with[m++] = env;
        for (int i = start; i < k; ++i) with[m++] = r[i];
        Ins *i = emit(O_CALLPTR);
        i->a = env; i->d = d; i->reg = (u8)regof(t->ret); i->args = with; i->nargs = m;
    }
    if (scalar(t->ret)) { out.t = t->ret; out.r = d; if (owns(t->ret)) out = keep(out, p); }
    if (out.tmp) out.tmp->s.loans = out.loans;
    return out;
}
static Val slice_expr(Node *e, bool mut, Pos p);
static bool part_of(Node *e) { return e->k == E_INDEX && e->b->k == E_RANGE; }
static Val part_view(Node *recv, const char *s) {       // xs[1..].sort() borrows the part the way the function needs it
    Type *t = type_of(recv->a);
    while (t->k == K_REF || t->k == K_HEAP) t = t->el;
    Method m;
    bool mut = t->el && (s == I("swap") || (!find_method(type_slice(t->el, false), s, &m) && find_method(type_slice(t->el, true), s, &m)));
    return slice_expr(recv, mut, recv->p);
}
static Val method(Node *e, Type *want) {
    Node *recv = e->a->a;
    const char *s = e->a->s;
    Pos at = e->p;
    bool constant = recv->k == E_STR && !(recv->flag & F_FIXED);        // a literal is there for the whole program
    Place p = constant ? temp_place(rvalue(recv, t_text), recv->p) : part_of(recv) ? temp_place(part_view(recv, s), recv->p) : place(recv);
    while (p.t->k == K_REF || p.t->k == K_HEAP) {           // methods of the box or reference itself come first
        Method m;
        if (p.t->k == K_HEAP && find_method(p.t, s, &m)) break;
        follow(&p, at);
    }
    check_live(p.v, recv->p);
    Field *f = field_of(p.t, s);
    if (f && (f->t->k == K_CLOSURE || f->t->k == K_FN)) {
        step(&p, f->name, f->t, f->off);
        use(&p, USE_READ, at);
        return call_value(f->t, f->t->k == K_FN ? place_load(&p) : place_ptr(&p), contents(&p), &e->list, at);
    }
    Val out;
    Var *held = hold(&p, at);
    if (list_method(e, &p, s, &out, held)) return out;
    let_go(held, at);
    if (s == I("clone") && !e->list.n) { Method m; if (!find_method(p.t, s, &m)) return copy_out(p, at); }
    Method m;
    bool found = find_method(p.t, s, &m);
    if (!found && (p.t->k == K_LIST || p.t->k == K_ARRAY)) {        // lists and arrays have everything views have
        for (int mut = 0; mut < 2 && !found; ++mut) {
            Type *view = type_slice(p.t->el, mut);
            if (!find_method(view, s, &m)) continue;
            Val self = fit(borrow(p, mut ? LOAN_MUT : LOAN_SHARED, recv->p), view, recv->p);
            return invoke(m.fn, m.env, &m.bind->args, &e->a->args, &self, &e->list, want, at);
        }
    }
    if (!found && p.t->k == K_SLICE && p.t->mut && find_method(type_slice(p.t->el, false), s, &m)) { Val self = fit(copy_out(p, at), type_slice(p.t->el, false), at); return invoke(m.fn, m.env, &m.bind->args, &e->a->args, &self, &e->list, want, at); }
    if (!found) {
        if (p.t->k == K_OPT) fail("E022", at, "this may be nen. Check it first: if (x != nen) { ... }");
        fail("E212", e->a->p, "%s has no function '%s'", p.t->name, s);
    }
    Node *self = m.fn->params.n ? m.fn->params.at[0] : 0;
    if (!self || self->s != I("self")) fail("E212", at, "'%s' does not take self; call it as %s::%s(...)", s, p.t->name, s);
    // The receiver is borrowed after the other values are ready, so that x.set(x.get()) works.
    Node *ty = self->type;
    int n = m.fn->params.n;
    if (e->list.n + 1 > n) fail("E100", at, "'%s' takes %d value%s, but %d given", s, n - 1, n == 2 ? "" : "s", e->list.n);
    Env *env = m.env;
    for (int i = 0; i < e->a->args.n && i < m.fn->args.n; ++i) env = bind_env(env, m.fn->args.at[i]->s, resolve(e->a->args.at[i], F->env));
    Val *v = mem(sizeof *v * (size_t)(n + 1));
    held = hold(&p, at);
    for (int i = 1; i < n; ++i) {
        Node *a = i - 1 < e->list.n ? e->list.at[i - 1] : m.fn->params.at[i]->a;
        if (!a) { explain(m.fn->p, "it is declared here"); fail("E100", at, "'%s' needs a value for '%s'", s, m.fn->params.at[i]->s); }
        v[i] = argument(a, m.fn->params.at[i], &env, &m.fn->args, 0);
    }
    let_go(held, at);
    if (self->flag & F_MOVE) v[0] = move_out(p, recv->p);
    else if (ty->k == TY_REF && (ty->flag & F_ALIAS)) v[0] = borrow(p, LOAN_ALIAS + !!(ty->flag & F_MUT), recv->p);
    else if (ty->k == TY_REF) v[0] = borrow(p, ty->flag & F_MUT ? LOAN_MUT : LOAN_SHARED, recv->p);
    else v[0] = copy_out(p, recv->p);
    v[0] = keep(v[0], recv->p);
    meets(&m.bind->args, &env, at);
    meets(&m.fn->args, &env, at);
    if (want && m.fn->type && unbound(m.fn->type, env, &m.fn->args, 0)) unify(m.fn->type, want, &env, &m.fn->args);
    for (int i = 0; i < m.fn->args.n; ++i) if (!env_find(env, m.fn->args.at[i]->s)) fail("E100", at, "cannot tell what '%s' is here", m.fn->args.at[i]->s);
    return call(instantiate(m.fn, env, at), v, n, at);
}
static Val path_call(Node *callee, Nodes *args, Type *want, Pos p) {
    Node *o = callee->a;
    const char *s = callee->s;
    if (o->s == I("Heap") && s == I("new")) {
        if (args->n != 1) fail("E100", p, "Heap::new takes the value to store");
        while (want && want->k == K_OPT) want = want->el;
        Type *el = want && want->k == K_HEAP ? want->el : o->list.n ? resolve(o->list.at[0], F->env) : 0;
        Val v = keep(fit(rvalue(args->at[0], el), el, args->at[0]->p), p);
        layout(v.t);
        int n = lit(v.t->size), box = emit_call("emp_alloc", R_PTR, 1, &n);
        store(v.t, box, 0, v);
        Loans l = v.loans;
        Type *t = type_heap(v.t);
        given_away(&v, p);
        return keep((Val){t, box, 0, l}, p);
    }
    Node *d = find_item(o->s, o->p);
    if (d && d->k == D_TYPE && !(d->flag & F_STRICT)) { Type *t = resolve(d->type, F->env); if (t->decl) d = t->decl; }
    Env *self = env_find(F->env, o->s);
    if (self && self->t && self->t->decl) { d = self->t->decl; if (!want || want->decl != d) want = self->t; }
    int tag = variant_of(d, s);
    if (tag >= 0) {
        Env *env = 0;
        if (o->list.n) env = resolve(o, F->env)->env;
        else if (self && self->t) env = self->t->env;
        return make_variant(d, tag, env, false, args, want, p);
    }
    Type *t = 0;
    Type *bare = want;
    while (bare && bare->k == K_OPT) bare = bare->el;
    if (d && d->args.n && !o->list.n) {
        if (bare && bare->decl == d) t = bare;
        else fail("E100", p, "cannot tell which %s this is. Give the variable a type, or write %s::<Type>::%s(...)", d->s, d->s, s);
    } else if (d && d->k == D_CONTRACT) fail("E212", p, "'%s' is a contract; call the function on a value", d->s);
    else t = resolve(o, F->env);
    Method m;
    if (!find_method(t, s, &m)) fail("E212", callee->p, "%s has no function '%s'", t->name, s);
    return invoke(m.fn, m.env, &m.bind->args, &callee->args, 0, args, want, p);
}
static Val call_expr(Node *e, Type *want) {
    Node *c = e->a;
    if (c->k == E_FIELD) return method(e, want);
    if (c->k == E_PATH) return path_call(c, &e->list, want, e->p);
    if (c->k == E_NAME) {
        Var *v = lookup(c->s);
        if (!v) {
            Node *fn = find_item(c->s, c->p);
            if (fn && fn->k == D_FN) return invoke(fn, 0, 0, &c->args, 0, &e->list, want, e->p);
            if (fn && fn->k == D_STRUCT && !(fn->flag & F_NAMED)) { while (want && want->k == K_OPT) want = want->el; return build(fn, 0, 0, 0, &fn->list, false, &e->list, want, e->p); }
            Type *bare = want;
            while (bare && bare->k == K_OPT) bare = bare->el;
            int tag = bare && bare->k == K_ENUM ? variant_of(bare->decl, c->s) : -1;
            if (tag >= 0) return make_variant(bare->decl, tag, bare->env, false, &e->list, bare, e->p);
            if (e->list.n == 1 && (c->s == I("len") || c->s == I("length") || c->s == I("size"))) fail("E033", c->p, "there is no function called '%s'. The length of xs is xs.len()", c->s);
            const char *near = nearest(c->s, true, c->p);
            if (near) fail("E033", c->p, "there is no function called '%s'. Did you mean '%s'?", c->s, near);
            fail("E033", c->p, "there is no function called '%s'", c->s);
        }
    }
    Place p = place(c);
    see_through(&p, c->p);
    if (p.t->k != K_CLOSURE && p.t->k != K_FN) fail("E100", c->p, "%s is not a function", p.t->name);
    use(&p, USE_READ, c->p);
    return call_value(p.t, p.t->k == K_FN ? place_load(&p) : place_ptr(&p), contents(&p), &e->list, e->p);
}

// ---- printing ---------------------------------------------------------------------------
static void show_node(Node *e) {
    if (e->k == E_STR && !(e->flag & F_FIXED)) { if (e->len) emit_call("emp_text", 0, 2, (int[]){const_text(e->s, e->len), lit(e->len)}); return; }
    push_scope(SC_TEMP, e->p);
    if (is_place(e)) { Place p = place(e); use(&p, USE_READ, e->p); show(p.t, place_load(&p), false); }
    else {
        Val v = rvalue(e, 0);
        if (v.t == t_nen) say("nen");
        else if (v.t == t_void) fail("E100", e->p, "this does not produce a value to print");
        else show(v.t, v.r, false);
    }
    end_scope();
}
static Val print(Node *e) {
    const char *s = e->s;
    if (s == I("assert_eq")) {
        Node cmp = {.k = E_BINARY, .p = e->p, .s = I("=="), .a = e->args.at[0], .b = e->args.at[1]};
        begin_if(not(condition(&cmp)));
        emit_call("emp_begin", 0, 0, 0);
        show_node(e->args.at[0]);
        say(" is not ");
        show_node(e->args.at[1]);
        crash(e->p, "assertion failed: ");
        end_if();
        return nothing();
    }
    if (s == I("assert")) begin_if(not(condition(e->args.at[0])));
    bool panics = s == I("panic") || s == I("assert"), text = s == I("format");
    if (panics || text) emit_call("emp_begin", 0, 0, 0); else F->f->talks = true;
    for (int i = 0; i < e->list.n; ++i) show_node(e->list.at[i]);
    if (panics) {
        if (!e->list.n && s == I("assert")) { const char *t = fmt("%.*s", e->args.at[0]->p.len, e->args.at[0]->p.file->text + e->args.at[0]->p.at); say(t); }
        crash(e->p, s == I("assert") ? "assertion failed: " : "");
        if (s == I("assert")) { end_if(); return nothing(); }
        F->dead = true;
        F->dead_at = e->p;
        return (Val){.t = t_never, .r = -1};
    }
    if (text) { Val v = temp(t_str, e->p); emit_call("emp_end", 0, 1, &v.r); return v; }
    if (s == I("println")) say("\n");
    return nothing();
}

// ---- passing values out of scopes --------------------------------------------------------
static bool brace(Scope *s) { return s->k != SC_TEMP && s->k != SC_HOLD; }
static const char *kind_name(Scope *s) { return s->k == SC_FN ? "function" : s->k == SC_LOOP ? "loop" : s->k == SC_MATCH ? "match" : s->k == SC_IF ? "if" : "block"; }
static void set_result(Scope *s, Val v, Pos p) {
    Var *r = s->res;
    if (v.t == t_never) return;
    if (r->t && r->t == t_void && v.t != t_void) { if (s->k == SC_FN) fail("E100", p, "this function returns nothing. Write its result type: ): %s", v.t->name); fail("E310", p, "this %s passes nothing on another path, but %s here", kind_name(s), v.t->name); }
    if (r->s.life != UNSET && r->t != t_void) { explain(r->s.where, "the first value is passed here"); fail("E310", p, "this %s may already have passed a value. To pass one and stop, write '!!'", kind_name(s)); }
    if (!r->t) {
        if (v.t == t_nen) fail("E100", p, "nen needs a type here, like ?i32");
        r->t = v.t;
    }
    if (r->t != t_void) {
        if (v.t == t_void) fail("E310", p, "this %s passes %s, but nothing here", kind_name(s), r->t->name);
        if (!fits(v.t, r->t) && !s->expect) { explain(s->p, "the first value it passes is %s", r->t->name); fail("E100", p, "this %s passes %s elsewhere, but %s here", kind_name(s), r->t->name, v.t->name); }
        v = fit(v, r->t, p);
        check_reach(v.loans, r, r->t, p);
        r->s.loans = join_loans(r->s.loans, v.loans);
        var_store(r, v);
        given_away(&v, p);
    }
    r->s.life = ALIVE;
    r->s.where = p;
}
static void collect(Scope *s, Val v, Pos p) {   // adds a loop's passed value to its list
    Var *r = s->res;
    if (v.t == t_void || v.t == t_never) return;
    Type *el = r->t ? r->t->el : v.t;
    if (!r->t) {
        if (v.t == t_nen) fail("E100", p, "nen needs a type here, like ?i32");
        r->t = type_list(v.t);
        give_storage(r);
        Code *out = F->out;
        F->out = s->pre;
        emit_zero(var_addr(r), 24);
        F->out = out;
    }
    if (!fits(v.t, el)) fail("E311", p, "this loop collects %s, but passes %s here", el->name, v.t->name);
    v = keep(fit(v, el, p), p);
    check_reach(v.loans, r, r->t, p);
    r->s.loans = join_loans(r->s.loans, v.loans);
    store(el, emit_call("emp_grow", R_PTR, 2, (int[]){var_addr(r), lit(el->size)}), 0, v);
    given_away(&v, p);
}
static Scope *target_of(Node *n) {
    Scope *s = F->scope;
    int count = 0;
    for (; s; s = s->up) {
        if (s->k == SC_GUARD) fail("E081", n->p, "a clean-up block cannot pass values or leave the scope it is cleaning up");
        if (!brace(s)) continue;
        ++count;
        if (n->type) { if (s->res && s->expect && s->expect == resolve(n->type, F->env)) return s; }
        else if (n->n) { if (count == (int)n->n) return s; if (s->k == SC_FN) fail("E312", n->p, "this counts %llu scopes, but the function ends after %d", (unsigned long long)n->n, count); }
        else if (n->s) {
            if (s->label == n->s || (n->s == I("fn") && s->k == SC_FN) || (n->s == I("loop") && s->k == SC_LOOP) || (n->s == I("match") && s->k == SC_MATCH)) return s;
        } else if (s->takes) return s;
    }
    if (n->type) fail("E506", n->p, "no enclosing scope expects %s", resolve(n->type, F->env)->name);
    if (n->s == I("loop") || n->s == I("match")) fail("E505", n->p, "this is not inside a %s", n->s);
    fail("E063", n->p, "no enclosing scope is labelled '%s'", n->s);
}
static void hoist(Scope *s, Node *a, Pos p) {
    Node *name = a->k == E_MOVE ? a->a : a;
    Var *v = name->k == E_NAME ? lookup(name->s) : 0;
    if (!v) fail("E310", a->p, "nothing takes this block's value. Assign the block to a variable, or pass a variable out by name");
    check_live(v, p);
    if (v->scope->depth < s->depth) return;     // already lives further out
    if (v->once) fail("E051", p, "'%s' can be read once and cannot leave its scope", v->name);
    if (v->param || v->captured) fail("E021", p, "'%s' is a parameter", v->name);
    for (Scope *x = F->scope; x != s->up; x = x->up) if (x->k == SC_LOOP) fail("E021", p, "a variable cannot leave a loop, which may declare it many times. Collect the values instead: lt list = while (...) { !value; };");
    Scope *to = s->up;
    while (!brace(to)) to = to->up;
    for (int i = 0; i < F->live.n; ++i) {
        Var *w = F->live.at[i];
        if (w != v && w->name == v->name && !w->temp && w->scope == to) { explain(w->p, "the other one is here"); fail("E021", p, "the outer scope already has a variable called '%s'", v->name); }
    }
    Scope *old = v->scope;
    v->scope = to;
    check_reach(v->s.loans, v, v->t, p);
    (void)old;
}
static void passing(Node *n) {
    Scope *s = target_of(n);
    bool bail = n->flag & F_BAIL;
    if (n->a && n->a->k == E_VOID) n->a = 0;
    if (s->k != SC_FN && s->k != SC_LOOP && !s->res) {              // a block that stands on its own
        if (n->a) hoist(s, n->a, n->p);
        if (bail) leave(s, s->out, n->p);
        return;
    }
    push_scope(SC_TEMP, n->p);
    Val v = nothing();
    if (n->a) {
        Type *want = s->res && s->res->t ? s->res->t : s->expect;
        if (s->k == SC_LOOP && s->next && s->res) want = want && (want->k == K_LIST) ? want->el : 0;
        Var *local = n->a->k == E_NAME ? lookup(n->a->s) : 0;
        if (local && local->t && !plain(local->t) && local->scope->depth >= s->depth && !local->captured && !has_loans(local) && local->s.life == ALIVE) v = move_out(place(n->a), n->a->p);
        else v = rvalue(n->a, want);        // a variable about to end hands its value over instead of copying it
        if (local && local->once && holds_ref(v.t)) fail("E051", n->p, "'%s' can be read once and cannot leave its scope", local->name);
        for (int i = 0; i < v.loans.n; ++i) if (v.loans.at[i].root->once) fail("E051", n->p, "a reference to '%s', which can be read once, cannot leave its scope", v.loans.at[i].root->name);
    }
    if (s->k == SC_LOOP && s->next) {
        if (s->res) collect(s, v, n->p);
        leave(s, bail ? s->out : s->next, n->p);
    } else {
        if (s->res) set_result(s, v, n->p);
        else if (v.t != t_void) fail("E310", n->p, "nothing takes the value this loop stops with");
        if (bail || s->k == SC_LOOP) leave(s, s->out, n->p);
    }
    bool dead = F->dead;
    F->dead = dead;
    end_scope();
}

// ---- patterns ---------------------------------------------------------------------------
typedef enum { BIND_VIEW, BIND_COPY, BIND_MOVE } BindMode;
static int find_variant(Type *t, Node *pat) {
    if (t->k != K_ENUM) return -1;
    layout(t);
    for (int i = 0; i < t->nvariants; ++i) if (t->variants[i].name == pat->s) return i;
    return -1;
}
static bool names_variant(Type *t, Node *pat) { return pat->k == P_VARIANT || (pat->k == P_BIND && !pat->flag && find_variant(t, pat) >= 0); }
static Field *pattern_fields(Type *t, Node *pat, int *count) {
    layout(t);
    if (pat->k == P_TUPLE) {
        if (t->k != K_TUPLE && !(t->k == K_STRUCT && !(t->decl->flag & F_NAMED)) && t->k != K_ARRAY) fail("E602", pat->p, "%s cannot be taken apart like this", t->name);
        if (t->k == K_ARRAY) {
            Field *f = mem(sizeof *f * (size_t)(t->n + 1));
            for (int i = 0; i < t->n; ++i) f[i] = (Field){0, t->el, i * t->el->size, 0};
            *count = (int)t->n;
            return f;
        }
        *count = t->nfields;
        return t->fields;
    }
    if (t->k == K_STRUCT) {
        if (pat->s != t->decl->s) fail("E307", pat->p, "this is %s, not %s", t->name, pat->s);
        *count = t->nfields;
        return t->fields;
    }
    int v = find_variant(t, pat);
    if (v < 0) fail("E307", pat->p, "%s has no variant '%s'", t->name, pat->s);
    *count = t->variants[v].n;
    return t->variants[v].fields;
}
static Node *sub_pattern(Node *pat, Field *f, int i, int count) {       // null when the pattern ignores this field
    if (pat->k == P_BIND) return 0;
    if (!(pat->flag & F_NAMED)) {
        if (pat->list.n != count) fail("E602", pat->p, "this has %d part%s, but the pattern names %d", count, count == 1 ? "" : "s", pat->list.n);
        return pat->list.at[i];
    }
    for (int k = 0; k < pat->list.n; ++k) if (pat->list.at[k]->s == f[i].name && f[i].name) return pat->list.at[k]->a;
    return 0;
}
static void check_names(Node *pat, Field *f, int count) {
    if (!(pat->flag & F_NAMED)) return;
    for (int k = 0; k < pat->list.n; ++k) {
        bool ok = !pat->list.at[k]->s;
        for (int i = 0; i < count; ++i) ok |= f[i].name == pat->list.at[k]->s;
        if (!ok) fail("E307", pat->list.at[k]->p, "there is no field '%s' here", pat->list.at[k]->s);
    }
}
static int test(Node *pat, Type *t, int ptr) {      // does the value at ptr match?
    while (t->k == K_REF || t->k == K_HEAP) { ptr = load(t, ptr, 0); t = t->el; }
    if (t->k == K_OPT && !(pat->k == P_VALUE && pat->a->k == E_NEN) && pat->k != P_ANY && pat->k != P_OR) {
        int slot = new_slot(4, 4, R_I32), tag = emit_load(M_8, false, ptr, 0);
        slot_set(slot, tag);
        if (pat->k == P_BIND) return slot_get(slot);
        begin_if(tag); slot_set(slot, test(pat, t->el, emit_offset(ptr, payload(t)))); end_if();
        return slot_get(slot);
    }
    switch (pat->k) {
    case P_ANY: return truth(1);
    case P_VALUE:
        if (pat->a->k == E_NEN) { if (t->k != K_OPT) fail("E022", pat->p, "%s is never nen", t->name); return not(emit_load(M_8, false, ptr, 0)); }
        if (texty(t)) {
            if (pat->a->k != E_STR) fail("E100", pat->p, "this is text");
            Val lit_text = rvalue(pat->a, t_text), have = t->k == K_LIST || t->k == K_SLICE ? (Val){t_text, ptr, 0, {0}} : slice_of(t_text, ptr, lit(t->n), (Loans){0}, pat->p);
            return equal(t_text, have.r, lit_text.r, pat->p);
        }
        if (!scalar(t)) fail("E100", pat->p, "%s cannot be compared with this", t->name);
        return arithmetic("==", (Val){t, load(t, ptr, 0), 0, {0}}, fit(rvalue(pat->a, t), t, pat->p), pat->p).r;
    case P_RANGE: {
        if (t->k != K_INT && t->k != K_CHAR) fail("E100", pat->p, "a range matches numbers and characters, not %s", t->name);
        Val x = {t, load(t, ptr, 0), 0, {0}};
        int lo = arithmetic(">=", x, fit(rvalue(pat->a, t), t, pat->a->p), pat->p).r, hi = arithmetic(pat->flag & F_INCLUSIVE ? "<=" : "<", x, fit(rvalue(pat->b, t), t, pat->b->p), pat->p).r;
        return emit_bin(B_AND, R_I32, false, lo, hi);
    }
    case P_OR: {
        int r = truth(0);
        for (int i = 0; i < pat->list.n; ++i) r = emit_bin(B_OR, R_I32, false, r, test(pat->list.at[i], t, ptr));
        return r;
    }
    case P_BIND: if (!names_variant(t, pat)) return truth(1);       // fallthrough
    default: {
        int count, slot = new_slot(4, 4, R_I32);
        Field *f = pattern_fields(t, pat, &count);
        check_names(pat, f, count);
        slot_set(slot, t->k == K_ENUM ? emit_cmp(B_EQ, emit_load(M_32, false, ptr, 0), truth(find_variant(t, pat))) : truth(1));
        for (int i = 0; i < count; ++i) {
            Node *s = sub_pattern(pat, f, i, count);
            if (!s || s->k == P_ANY || (s->k == P_BIND && f[i].t->k != K_OPT && !names_variant(f[i].t, s))) continue;
            begin_if(slot_get(slot));
            slot_set(slot, test(s, f[i].t, emit_offset(ptr, f[i].off)));
            end_if();
        }
        return slot_get(slot);
    }
    }
}
// Declares the names in a pattern. `from` is where the value lives.
static void bind(Node *pat, Place from, BindMode mode, bool top) {
    Type *t = from.t;
    if (mode != BIND_MOVE) while (t->k == K_REF || t->k == K_HEAP) { if (pat->k == P_BIND && !names_variant(t, pat)) break; follow(&from, pat->p); t = from.t; }
    if (t->k == K_OPT && pat->k != P_ANY && pat->k != P_VALUE && (top || pat->k != P_BIND)) { step(&from, I("?"), t->el, payload(t)); t = t->el; }
    if (pat->k == P_BIND && !names_variant(t, pat)) {
        for (int i = 0; i < F->live.n; ++i) if (F->live.at[i]->name == pat->s && !F->live.at[i]->temp && F->live.at[i]->scope == lexical()) fail("E021", pat->p, "'%s' is already declared in this scope", pat->s);
        Scope *here = F->scope;
        F->scope = lexical();
        if (mode == BIND_VIEW) {
            Var *v = new_var(pat->s, pat->p, t);
            v->ptr = place_ptr(&from);
            v->captured = true;
            F->scope = here;
            return;
        }
        Val x;
        if (mode == BIND_MOVE) {
            if (pat->flag & F_REF) fail("E308", pat->p, "the value is being moved, so nothing can refer to it");
            Var *v = new_var(pat->s, pat->p, t);
            v->ptr = place_ptr(&from);
            v->s.mut = pat->flag & F_MUT;
            v->s.loans = from.v->s.loans;
            F->scope = here;
            return;
        }
        if (pat->flag & F_MOVE) fail("E308", pat->p, "to move values out, match on the moved value: match (#value)");
        F->scope = here;
        if (pat->flag & F_REF) x = borrow(from, pat->flag & F_MUT ? LOAN_MUT : LOAN_SHARED, pat->p);
        else if (plain(t)) x = copy_out(from, pat->p);
        else x = borrow(from, LOAN_SHARED, pat->p);
        F->scope = lexical();
        Var *v = new_var(pat->s, pat->p, x.t);
        v->s.mut = pat->flag & F_MUT;
        v->s.loans = x.loans;
        var_store(v, x);
        given_away(&x, pat->p);
        F->scope = here;
        return;
    }
    if (pat->k == P_ANY || pat->k == P_VALUE || pat->k == P_RANGE || pat->k == P_OR) {
        if (mode == BIND_MOVE) emit_drop(t, place_ptr(&from));
        return;
    }
    if (mode == BIND_MOVE && find_hook(t, 0)) fail("E308", pat->p, "%s has a destructor, so it cannot be taken apart", t->name);
    int count;
    Field *f = pattern_fields(t, pat, &count);
    check_names(pat, f, count);
    place_ptr(&from);
    for (int i = 0; i < count; ++i) {
        Node *s = sub_pattern(pat, f, i, count);
        Place q = from;
        step(&q, f[i].name ? f[i].name : I("[]"), f[i].t, f[i].off);
        if (s) bind(s, q, mode, false);
        else if (mode == BIND_MOVE) emit_drop(f[i].t, place_ptr(&q));
    }
}

// Exhaustiveness: is there a value that no row matches? Rows are lists of patterns.
typedef VEC(Node **) Rows;
static bool always(Type *t, Node *p) { return p->k == P_ANY || (p->k == P_BIND && !names_variant(t, p) && t->k != K_OPT); }
static bool gap(Rows rows, Type **types, int width, Buf *example) {
    if (!width) return !rows.n;
    Type *t = types[0];
    while (t->k == K_REF || t->k == K_HEAP) t = t->el;
    static Node any = {.k = P_ANY};
    Rows open = {0};                    // alternatives become rows of their own
    for (int i = 0; i < rows.n; ++i) {
        if (rows.at[i][0]->k != P_OR) { push(&open, rows.at[i]); continue; }
        for (int k = 0; k < rows.at[i][0]->list.n; ++k) {
            Node **r = mem(sizeof *r * (size_t)width);
            memcpy(r, rows.at[i], sizeof *r * (size_t)width);
            r[0] = rows.at[i][0]->list.at[k];
            push(&open, r);
        }
    }
    int choices = t->k == K_ENUM ? t->decl->list.n : t->k == K_BOOL || t->k == K_OPT ? 2 : t->k == K_STRUCT || t->k == K_TUPLE || t->k == K_ARRAY ? 1 : 0;
    layout(t);
    bool split = false;                 // a type that contains itself is only opened as far as the patterns look
    for (int i = 0; i < open.n; ++i) split |= !always(t, open.at[i][0]);
    if (!choices || !split) {
        Rows rest = {0};
        for (int i = 0; i < open.n; ++i) if (always(t, open.at[i][0])) push(&rest, open.at[i] + 1);
        if (!gap(rest, types + 1, width - 1, example)) return false;
        put(example, "%s", "other values");
        return true;
    }
    for (int c = 0; c < choices; ++c) {
        Field one = {0, t->k == K_OPT ? t->el : 0, 0, 0}, *f = &one;
        int n = 0;
        if (t->k == K_ENUM) { f = t->variants[c].fields; n = t->variants[c].n; }
        else if (t->k == K_OPT) n = c;
        else if (t->k == K_STRUCT || t->k == K_TUPLE) { f = t->fields; n = t->nfields; }
        else if (t->k == K_ARRAY) { n = (int)t->n; f = mem(sizeof *f * (size_t)(n + 1)); for (int i = 0; i < n; ++i) f[i].t = t->el; }
        Type **inner = mem(sizeof *inner * (size_t)(n + width));
        for (int i = 0; i < n; ++i) inner[i] = f[i].t;
        memcpy(inner + n, types + 1, sizeof *inner * (size_t)(width - 1));
        Rows rest = {0};
        for (int i = 0; i < open.n; ++i) {
            Node *p = open.at[i][0];
            bool wild = p->k == P_ANY || (p->k == P_BIND && !names_variant(t, p) && t->k != K_OPT), hit = wild;
            if (!wild) {
                if (t->k == K_ENUM) hit = names_variant(t, p) && find_variant(t, p) == c;
                else if (t->k == K_BOOL) hit = p->k == P_VALUE && (int)p->a->n == c;
                else if (t->k == K_OPT) hit = (p->k == P_VALUE && p->a->k == E_NEN) ? c == 0 : c == 1;
                else hit = true;
            }
            if (!hit) continue;
            Node **r = mem(sizeof *r * (size_t)(n + width));
            for (int k = 0; k < n; ++k) {
                r[k] = &any;
                if (wild) continue;
                if (t->k == K_OPT) r[k] = p->k == P_BIND ? &any : p;
                else { Node *s = sub_pattern(p, f, k, n); if (s) r[k] = s; }
            }
            memcpy(r + n, open.at[i] + 1, sizeof *r * (size_t)(width - 1));
            push(&rest, r);
        }
        if (gap(rest, inner, n + width - 1, example)) {
            if (t->k == K_ENUM) { example->n = 0; put(example, "%s::%s", t->decl->s, t->variants[c].name); }
            if (t->k == K_BOOL) { example->n = 0; put(example, "%s", c ? "true" : "false"); }
            if (t->k == K_OPT && !c) { example->n = 0; put(example, "nen"); }
            return true;
        }
    }
    return false;
}

// ---- if, match, loops and blocks ----------------------------------------------------------
// A construct whose value is used gets a result variable; `!` and `!!` inside it fill that in.
static Var *result_var(Type *want, Pos p) {
    Var *r = new_temp(want, p);
    r->result = true;
    r->s.life = UNSET;
    return r;
}
static Val result_of(Var *r, Pos p, const char *what) {
    if (F->dead) return (Val){.t = t_never, .r = -1};
    if (!r->t) return nothing();
    if (r->t == t_void) return nothing();
    if (r->s.life == UNSET || r->s.life == PARTLY) fail("E310", p, "this %s does not pass a value on every path", what);
    return (Val){r->t, var_load(r), r, r->s.loans};
}
static Scope *body(Node *b, ScopeKind k, Var *res, Type *want, Join *out, bool takes) {
    Scope *s = push_scope(k, b->p);
    if (b->k == E_BLOCK) s->end = (int)b->f;
    s->label = b->k == E_BLOCK ? b->s : 0;
    for (Scope *u = s->up; s->label && u; u = u->up) if (u->label == s->label) fail("E064", b->p, "an enclosing scope is already labelled '%s'", s->label);
    s->res = res;
    s->expect = want;
    s->out = out;
    s->takes = takes;
    return s;
}
static void close_into(Join *j, Pos p) {        // ends a scope whose paths meet at j
    end_scope();
    if (!F->dead) { add_edge(j, p); emit(O_BR)->a = j->label; }
}
static void run_body(Node *b) {                 // a block, or a single value that is passed on
    if (b->k == E_BLOCK) { if (b->flag & F_UNSAFE) ++F->unsafe; statements(&b->list); if (b->flag & F_UNSAFE) --F->unsafe; return; }
    Scope *s = F->scope;
    push_scope(SC_TEMP, b->p);
    Val v = rvalue(b, s->res ? (s->res->t ? s->res->t : s->expect) : 0);
    if (s->res) set_result(s, v, b->p);
    end_scope();
}
static Val block_expr(Node *e, Type *want, bool value) {
    Join *out = new_join();
    Var *res = value ? result_var(want, e->p) : 0;
    op_label(O_BLOCK, out->label);
    body(e, SC_BLOCK, res, want, out, true);
    run_body(e);
    close_into(out, e->p);
    emit(O_END);
    meet(out);
    return value ? result_of(res, e->p, "block") : nothing();
}
static Place subject(Node *e, bool *moved) {
    *moved = false;
    if (e->k == E_MOVE) { *moved = true; Val v = keep(rvalue(e, 0), e->p); return var_place(v.tmp); }
    if (!is_place(e)) { Val v = rvalue(e, 0); *moved = v.t->k != K_REF; return temp_place(v, e->p); }
    Place p = place(e);
    check_live(p.v, e->p);
    return p;
}
static void open_pattern(Node *pat, Place p, bool moved, bool top) {
    if (moved) { Var *owner = p.v; bind(pat, p, BIND_MOVE, top); end_life(owner, MOVED, pat->p); }
    else bind(pat, p, BIND_COPY, top);
}
static void branch(Node *b, Var *res, Type *want, Join *out, bool value, Vars *known, Node *pat, Place *p, bool moved) {
    if (b->k == E_IF) {                         // else if
        Scope *s = push_scope(SC_HOLD, b->p);
        (void)s;
        learn(known);
        Val v = control(b, want, value);
        if (value && !F->dead) { Scope fake = {.k = SC_IF, .res = res, .expect = want, .p = b->p, .depth = F->scope->depth}; set_result(&fake, v, b->p); }
        end_scope();
        if (!F->dead) { add_edge(out, b->p); emit(O_BR)->a = out->label; }
        return;
    }
    body(b, SC_IF, res, want, out, value);
    learn(known);
    if (pat) open_pattern(pat, *p, moved, true);
    run_body(b);
    close_into(out, b->p);
}
static Val if_expr(Node *e, Type *want, bool value) {
    if (value && !e->c) fail("E310", e->p, "an if used as a value needs an else");
    Join *out = new_join();
    Var *res = value ? result_var(want, e->p) : 0;
    push_scope(SC_HOLD, e->p);
    op_label(O_BLOCK, out->label);
    Vars yes = {0}, no = {0};
    Place p = {0};
    bool moved = false;
    if (e->d) {
        p = subject(e->a, &moved);
        begin_if(test(e->d, p.t, place_ptr(&p)));
    } else {
        facts(e->a, true, &yes);
        facts(e->a, false, &no);
        begin_if(condition(e->a));
    }
    Snapshot before = take_snapshot();
    branch(e->b, res, want, out, value, &yes, e->d, &p, moved);
    begin_else();
    restore(&before);
    F->dead = false;
    if (e->c) branch(e->c, res, want, out, value, &no, 0, 0, false);
    else { learn(&no); add_edge(out, e->p); emit(O_BR)->a = out->label; }
    end_if();
    emit(O_TRAP);                               // both branches have already left
    emit(O_END);
    meet(out);
    end_scope();
    return value ? result_of(res, e->p, "if") : nothing();
}
static Val match_expr(Node *e, Type *want, bool value) {
    Join *out = new_join();
    Var *res = value ? result_var(want, e->p) : 0;
    push_scope(SC_HOLD, e->p);
    bool moved;
    Place p = subject(e->a, &moved);
    int ptr = place_ptr(&p);
    op_label(O_BLOCK, out->label);
    Rows rows = {0};
    Type *types[1] = {p.t};
    Snapshot before = take_snapshot();
    for (int i = 0; i < e->list.n; ++i) {
        Node *arm = e->list.at[i];
        Buf unused = {0};
        if (!gap(rows, types, 1, &unused)) fail("E306", arm->a->p, "the patterns above already cover everything, so this one never matches");
        if (!arm->b) { Node **r = mem(sizeof *r); *r = arm->a; push(&rows, r); }
        restore(&before);
        F->dead = false;
        int next = new_label();
        op_label(O_BLOCK, next);
        push_scope(SC_TEMP, arm->p);
        brif(not(test(arm->a, p.t, ptr)), next);
        end_scope();
        if (arm->b) {
            Snapshot s = take_snapshot();
            body(arm->c, SC_IF, 0, 0, 0, false);
            Var *held = hold(&p, arm->p);
            bind(arm->a, p, BIND_VIEW, true);
            int ok = condition(arm->b);
            let_go(held, arm->p);
            end_scope();
            restore(&s);
            brif(not(ok), next);
        }
        body(arm->c, SC_MATCH, res, want, out, value);
        open_pattern(arm->a, p, moved, true);
        if (arm->c->k != E_BLOCK && !value) { push_scope(SC_TEMP, arm->c->p);
            Val v = rvalue(arm->c, 0);
            if (v.t != t_void && v.t != t_never && arm->c->k != E_CALL) fail("E037", arm->c->p, "this value is not used. To pass the match's value on, write '!match'");
            end_scope();
        }
        else run_body(arm->c);
        close_into(out, arm->p);
        emit(O_END);
    }
    Buf example = {0};
    if (gap(rows, types, 1, &example)) { put_bytes(&example, "", 1); fail("E305", e->p, "this match does not cover %s", example.at); }
    emit(O_TRAP);
    emit(O_END);
    meet(out);
    end_scope();
    return value ? result_of(res, e->p, "match") : nothing();
}

// Loops are lowered once under the assumption that nothing changes between rounds. If a round
// ends knowing less than it started with, the attempt is thrown away and repeated.
typedef struct {
    Node *e;
    Var *index, *end, *seq;             // hidden variables of a `for`
    Type *el; int kind;
} Loop;
enum { FOR_NONE, FOR_COUNT, FOR_SEQ, FOR_NEXT };

static bool enumerated(Node *e) { return e->k == E_CALL && e->a->k == E_FIELD && e->a->s == I("enumerate") && !e->list.n; }
static void loop_step(Loop *l) {
    if (l->index) var_store(l->index, (Val){l->index->t, emit_bin(B_ADD, regof(l->index->t), false, var_load(l->index), emit_int(regof(l->index->t), 1)), 0, {0}});
}
static void loop_test(Loop *l, Scope *s) {      // leaves the loop when it is finished
    Node *e = l->e;
    if (e->k == E_LOOP) return;
    int stop;
    Vars yes = {0}, no = {0};
    if (e->k == E_WHILE) {
        if (e->d) return;                       // while let tests after opening the round
        facts(e->a, true, &yes);
        facts(e->a, false, &no);
        stop = not(condition(e->a));
    } else if (l->kind == FOR_NEXT) return;
    else stop = emit_cmp(l->index->t->sign ? B_SGE : B_UGE, var_load(l->index), var_load(l->end));
    Snapshot now = take_snapshot();
    begin_if(stop);
    learn(&no);
    if (e->args.n) { body(e->args.at[0], SC_BLOCK, s->res, 0, s->out, false); statements(&e->args.at[0]->list); end_scope(); }
    if (!F->dead) { add_edge(s->out, e->p); emit(O_BR)->a = s->out->label; }
    end_if();
    restore(&now);
    F->dead = false;
    learn(&yes);
}
static void loop_open(Loop *l, Scope *s, Pos p) {       // declares the round's variables
    Node *e = l->e;
    if (e->k == E_WHILE && e->d) {
        bool moved;
        Place q = subject(e->a, &moved);
        Snapshot now = take_snapshot();
        begin_if(not(test(e->d, q.t, place_ptr(&q))));
        leave(s, s->out, p);
        end_if();
        restore(&now);
        F->dead = false;
        open_pattern(e->d, q, moved, true);
        return;
    }
    if (l->kind == FOR_COUNT) {
        if (!e->a) return;
        if (e->a->k != P_BIND && e->a->k != P_ANY) fail("E602", e->a->p, "a range gives one number each round");
        Val v = keep((Val){l->index->t, var_load(l->index), 0, {0}}, p);
        if (e->a->k == P_BIND) bind(e->a, var_place(v.tmp), BIND_COPY, false);
        return;
    }
    if (l->kind == FOR_NEXT) {
        Method m;
        find_method(l->seq->t, I("next"), &m);
        Val self = borrow(var_place(l->seq), LOAN_MUT, p);
        Val v = keep(invoke(m.fn, m.env, &m.bind->args, 0, &self, &(Nodes){0}, 0, p), p);
        if (v.t->k != K_OPT) fail("E601", p, "'next' must return a voidable value, ending with nen");
        Snapshot now = take_snapshot();
        begin_if(not(emit_load(M_8, false, var_addr(v.tmp), 0)));
        leave(s, s->out, p);
        end_if();
        restore(&now);
        F->dead = false;
        if (!e->a) return;
        Place q = var_place(v.tmp);
        step(&q, I("?"), v.t->el, payload(v.t));
        bind(e->a, q, BIND_MOVE, false);
        end_life(v.tmp, MOVED, p);
        return;
    }
    if (l->kind != FOR_SEQ) return;
    bool counted = enumerated(e->b);
    Node *item = e->a;
    if (counted) {
        if (!item || item->k != P_TUPLE || item->list.n != 2) fail("E602", item ? item->p : p, "enumerate gives two values each round: for (i, x) in ...");
        Val i = keep((Val){t_u64, var_load(l->index), 0, {0}}, p);
        if (item->list.at[0]->k != P_ANY) bind(item->list.at[0], var_place(i.tmp), BIND_COPY, false);
        item = item->list.at[1];
    }
    if (!item) return;
    Place q = var_place(l->seq);
    while (q.t->k == K_REF) follow(&q, p);
    int buf, len;
    list_parts(&q, &buf, &len);
    bool owned = l->seq->t->k == K_LIST || l->seq->t->k == K_ARRAY;
    into_elements(&q);
    q.t = l->el;
    q.addr = element(l->el, buf, var_load(l->index));
    q.off = 0;
    q.slot = -1;
    if (owned) {                                // take the element and leave an empty one behind
        Var *t = new_temp(l->el, p);
        give_storage(t);
        emit_copy(var_addr(t), q.addr, l->el->size);
        emit_zero(q.addr, l->el->size);
        t->s.loans = l->seq->s.loans;
        bind(item, var_place(t), BIND_MOVE, false);
        end_life(t, MOVED, p);
        return;
    }
    if (item->k == P_BIND && (q.via == VIA_MUT)) {
        Val r = borrow(q, LOAN_MUT, item->p);
        Scope *here = F->scope;
        F->scope = lexical();
        Var *v = new_var(item->s, item->p, r.t);
        v->s.loans = r.loans;
        var_store(v, r);
        F->scope = here;
        return;
    }
    bind(item, q, BIND_COPY, false);
}
static void loop_begin(Loop *l) {
    Node *e = l->e;
    if (e->k != E_FOR) return;
    Pos p = e->b->p;
    if (e->b->k == E_RANGE) {
        if (!e->b->b) fail("E600", p, "this range has no end; use loop { } instead");
        Val a, b;
        if (literal(e->b->a) && !literal(e->b->b)) { b = rvalue(e->b->b, 0); a = rvalue(e->b->a, b.t); }
        else { a = rvalue(e->b->a, 0); b = rvalue(e->b->b, a.t); }
        if (a.t->k != K_INT) fail("E600", p, "a range counts integers, not %s", a.t->name);
        b = fit(b, a.t, e->b->b->p);
        l->kind = FOR_COUNT;
        l->index = new_temp(a.t, p);
        l->end = new_temp(a.t, p);
        var_store(l->index, a);
        if (e->b->flag & F_INCLUSIVE) b.r = emit_bin(B_ADD, regof(a.t), false, b.r, emit_int(regof(a.t), 1));
        var_store(l->end, b);
        return;
    }
    Node *seq = e->b;
    if (enumerated(seq)) seq = seq->a->a;
    Val v;
    if (is_place(seq)) {
        Place q = place(seq);
        Type *t = q.t;
        while (t->k == K_REF || t->k == K_HEAP) t = t->el;
        Method m;
        if ((t->k == K_STRUCT || t->k == K_ENUM) && find_method(t, I("next"), &m)) { see_through(&q, p); v = borrow(q, LOAN_MUT, p); }
        else if (t->k == K_INT) fail("E601", p, "count with a range: for i in 0..%s", seq->k == E_NAME ? seq->s : "n");
        else if (q.t->k == K_REF && q.t->mut) v = copy_out(q, p);
        else { see_through(&q, p); v = q.t->k == K_SLICE ? copy_out(q, p) : borrow(q, LOAN_SHARED, p); }
    } else v = part_of(seq) ? part_view(seq, 0) : rvalue(seq, 0);
    v = keep(v, p);
    l->seq = v.tmp;
    Type *t = v.t;
    while (t->k == K_REF) t = t->el;
    Method m;
    if (t->k == K_LIST || t->k == K_ARRAY || t->k == K_SLICE) {
        l->kind = FOR_SEQ;
        l->el = t->el;
        layout(t->el);
        if ((v.t == t) && t->k != K_SLICE && has_hook(t->el)) fail("E601", p, "%s has a destructor, so it is taken out one at a time: while let x = list.pop() { ... }", t->el->name);
        l->index = new_temp(t_u64, p);
        l->end = new_temp(t_u64, p);
        var_store(l->index, (Val){t_u64, lit(0), 0, {0}});
        Place q = var_place(l->seq);
        while (q.t->k == K_REF) follow(&q, p);
        int buf, len;
        list_parts(&q, &buf, &len);
        var_store(l->end, (Val){t_u64, len, 0, {0}});
        return;
    }
    if ((t->k == K_STRUCT || t->k == K_ENUM) && find_method(t, I("next"), &m)) {
        l->kind = FOR_NEXT;
        if (v.t->k == K_REF) return;
        return;
    }
    fail("E601", p, "%s cannot be gone through with for. Bind it to Iterator, with fn next(self: &mut Self): ?Item", t->name);
}
static Val loop_expr(Node *e, Type *want, bool value) {
    push_scope(SC_HOLD, e->p);
    Var *res = 0;
    if (value) {                                // the result outlives the loop's hidden variables
        F->scope = F->scope->up;
        res = result_var(want, e->p);
        F->scope = push_scope(SC_HOLD, e->p);
    }
    Loop l = {.e = e};
    loop_begin(&l);
    bool collects = value && e->k != E_LOOP;
    Code *pre = mem(sizeof *pre);
    emit(O_SUB)->code = pre;
    if (collects) {
        if (want) { Type *t = want; while (t->k == K_OPT) t = t->el; if (t->k != K_LIST) fail("E100", e->p, "this loop collects a list, not %s", want->name); res->t = t; Code *out = F->out; give_storage(res); F->out = pre; emit_zero(var_addr(res), 24); F->out = out; }
        res->s.life = ALIVE;
    }
    Snapshot start = take_snapshot();
    int code = F->out->n;
    for (int tries = 0;; ++tries) {
        Join *out = new_join(), *next = new_join();
        int head = new_label();
        op_label(O_BLOCK, out->label);
        op_label(O_LOOP, head);
        Scope *s = body(e->k == E_FOR ? e->c : e->b, SC_LOOP, res, want, out, true);
        s->pre = pre;
        s->next = e->k == E_LOOP && value ? 0 : next;
        Scope *hold = s->up;
        F->scope = hold;                        // the test belongs to the loop, not to a round
        Scope test_scope = *s;
        test_scope.depth = hold->depth + 1;
        loop_test(&l, s);
        F->scope = s;
        op_label(O_BLOCK, next->label);
        push_scope(SC_TEMP, e->p);
        Scope *round = F->scope;
        loop_open(&l, s, e->p);
        (void)round;
        statements(&(e->k == E_FOR ? e->c : e->b)->list);
        end_scope();
        close_into(next, e->p);
        emit(O_END);
        meet(next);
        if (!F->dead) {
            if (e->k == E_WHILE && e->c) { push_scope(SC_HOLD, e->c->p); bool was = false; (void)was; statement(e->c); end_scope(); }
            loop_step(&l);
            Snapshot back = take_snapshot();
            if (grew(&start, &back, e->p) && tries < 8) {
                F->out->n = code;
                restore(&start);
                F->dead = false;
                F->scope = hold;
                if (res && !collects) { res->t = want; res->slot = -1; }
                continue;
            }
            op_label(O_BR, head);
        }
        emit(O_TRAP);
        emit(O_END);
        emit(O_END);
        meet(out);
        F->scope = hold;
        break;
    }
    end_scope();
    if (!value) return nothing();
    if (collects) {
        if (!res->t) fail("E310", e->p, "this loop passes no values to collect");
        if (F->dead) return (Val){.t = t_never, .r = -1};
        return (Val){res->t, var_load(res), res, res->s.loans};
    }
    return result_of(res, e->p, "loop");
}
static Val control(Node *e, Type *want, bool value) {
    switch (e->k) {
    case E_IF: return if_expr(e, want, value);
    case E_MATCH: return match_expr(e, want, value);
    case E_BLOCK: return block_expr(e, want, value);
    default: return loop_expr(e, want, value);
    }
}

// ---- closures ---------------------------------------------------------------------------
static VEC(Type *) closure_types;
static VEC(const char *) closure_names;
static const char *closure_name(Type *t) {
    for (int i = 0; i < closure_types.n; ++i) if (closure_types.at[i] == t) return closure_names.at[i];
    return "?";
}
static void finish_fn(Var *res, Join *out, Type **ret, Pos p, bool declared);
static Val closure(Node *e) {
    int n = e->args.n;
    Field *f = mem(sizeof *f * (size_t)(n + 1));
    Val *caps = mem(sizeof *caps * (size_t)(n + 1));
    Type **orig = mem(sizeof *orig * (size_t)(n + 1));
    for (int i = 0; i < n; ++i) {
        Node *c = e->args.at[i];
        if (!lookup(c->s)) fail("E033", c->p, "there is no variable called '%s'", c->s);
        Node name = {.k = E_NAME, .p = c->p, .s = c->s};
        Place p = place(&name);
        orig[i] = p.t;
        caps[i] = keep(c->flag & F_REF ? borrow(p, c->flag & F_MUT ? LOAN_MUT : LOAN_SHARED, c->p) : c->flag & F_MOVE ? move_out(p, c->p) : copy_out(p, c->p), c->p);
        f[i] = (Field){c->s, caps[i].t, 0, 0};
    }
    Type **params = mem(sizeof *params * (size_t)(e->params.n + 1));
    for (int i = 0; i < e->params.n; ++i) params[i] = resolve(e->params.at[i]->type, F->env);
    Type *ret = e->type ? resolve(e->type, F->env) : 0;
    Type *t = type_closure(e, f, n, params, e->params.n, ret);
    layout(t);
    // The body becomes a function that receives the captures by address.
    static int ids;
    const char *name = fmt("emp.closure.%d", ++ids);
    Func *fn = add_func(name);
    push(&closure_types, t);
    push(&closure_names, name);
    Env *env = F->env;
    Fn *outer = F;
    Inst *in = mem(sizeof *in);
    Node *decl = mem(sizeof *decl);
    *decl = (Node){.k = D_FN, .p = e->p, .s = I("this closure"), .params = e->params};
    *in = (Inst){.fn = decl, .env = env, .f = fn, .params = params, .nparams = e->params.n, .ret = ret, .from = ~0u};
    enter(fn);
    F->env = env;
    F->inst = in;
    F->trusted = outer->trusted;
    param(fn, R_PTR);
    param(fn, R_PTR);
    Join *out = new_join();
    push_scope(SC_HOLD, e->p);
    Var *res = new_var("the result", e->p, ret);
    Scope *s = push_scope(SC_FN, e->p);
    if (e->b) s->end = (int)e->b->f;
    res->temp = res->result = res->returned = true;
    res->s.life = UNSET;
    s->res = res;
    s->takes = true;
    s->expect = ret;
    s->out = out;
    for (int i = 0; i < e->params.n; ++i) param(fn, scalar(params[i]) ? regof(params[i]) : R_PTR);
    op_label(O_BLOCK, out->label);
    for (int i = 0; i < n; ++i) {
        Node *c = e->args.at[i];
        Var *v = new_var(c->s, c->p, orig[i]);
        int at = emit_offset(1, t->fields[i].off);
        v->ptr = c->flag & F_REF ? emit_load(M_PTR, false, at, 0) : at;
        v->param = true;
        v->s.mut = c->flag & F_MUT;
        v->captured = !(c->flag & F_MUT);
        if (holds_ref(orig[i])) {
            Var *o = new_var(c->s, c->p, 0);
            o->origin = true; o->index = -1; o->scope = 0; o->temp = true;
            add_loan(&v->s.loans, (Loan){.root = o, .kind = LOAN_SHARED});
        }
    }
    for (int i = 0; i < e->params.n; ++i) {
        Node *a = e->params.at[i];
        Var *v = new_var(a->s, a->p, params[i]);
        v->param = true;
        v->s.mut = a->flag & F_MUT;
        if (scalar(params[i])) var_store(v, (Val){params[i], 2 + i, 0, {0}});
        else v->ptr = 2 + i;
        if (holds_ref(params[i])) {
            Var *o = new_var(a->s, a->p, 0);
            o->origin = true; o->index = i; o->scope = 0; o->temp = true;
            add_loan(&v->s.loans, (Loan){.root = o, .kind = (u8)(params[i]->mut ? LOAN_MUT : LOAN_SHARED)});
        }
    }
    if (e->b) statements(&e->b->list);
    else {
        push_scope(SC_TEMP, e->a->p);
        Val v = rvalue(e->a, ret);
        if (v.t == t_void) { if (!res->t) res->t = t_void; } else set_result(s, v, e->a->p);
        end_scope();
    }
    finish_fn(res, out, &t->ret, e->p, ret != 0);
    F = outer;
    Val v = temp(t, e->p);
    for (int i = 0; i < n; ++i) { store(t->fields[i].t, v.r, t->fields[i].off, caps[i]); v.loans = join_loans(v.loans, caps[i].loans); given_away(&caps[i], e->p); }
    v.tmp->s.loans = v.loans;
    return v;
}

// ---- expressions ------------------------------------------------------------------------
static Val try_expr(Node *e, Type *want) {
    (void)want;
    Val v = keep(rvalue(e->a, 0), e->a->p);
    Type *t = v.t, *ret = F->inst->ret;
    Scope *fn = F->scope;
    while (fn->k != SC_FN) { if (fn->k == SC_GUARD) fail("E081", e->p, "a clean-up block cannot leave the function. Use '?_' to drop the error"); fn = fn->up; }
    layout(t);
    if (t->k == K_OPT) {
        Snapshot now = take_snapshot();
        begin_if(not(emit_load(M_8, false, v.r, 0)));
        if (!ret || ret->k != K_OPT) fail("E321", e->p, "'?!!' passes nen on, so this function must return a voidable type");
        set_result(fn, (Val){.t = t_nen, .r = -1}, e->p);
        end_life(v.tmp, MOVED, e->p);
        leave(fn, fn->out, e->p);
        end_if();
        restore(&now);
        F->dead = false;
        end_life(v.tmp, MOVED, e->p);
        Var *x = new_temp(t->el, e->p);
        x->ptr = emit_offset(v.r, payload(t));
        x->s.loans = v.loans;
        return (Val){t->el, var_load(x), x, v.loans};
    }
    int ok = t->k == K_ENUM ? variant_of(t->decl, I("Ok")) : -1, err = t->k == K_ENUM ? variant_of(t->decl, I("Err")) : -1;
    if (ok < 0 || err < 0) fail("E321", e->p, "'?!!' works on a Result or a voidable value, not %s", t->name);
    if (!ret || ret->k != K_ENUM || ret->decl != t->decl) fail("E321", e->p, "'?!!' passes the error on, so this function must return a Result");
    Field *bad = t->variants[err].fields, *good = t->variants[ok].fields;
    layout(ret);
    Field *to = ret->variants[err].fields;
    if (to[0].t != bad[0].t) fail("E321", e->p, "this fails with %s, but the function returns %s. Convert it with .map_err(...)", bad[0].t->name, to[0].t->name);
    Snapshot now = take_snapshot();
    begin_if(emit_cmp(B_EQ, emit_load(M_32, false, v.r, 0), truth(err)));
    Val out = temp(ret, e->p);
    emit_store(M_32, out.r, 0, truth(err));
    if (bad[0].t != t_void) { layout(bad[0].t); emit_copy(emit_offset(out.r, to[0].off), emit_offset(v.r, bad[0].off), bad[0].t->size); }
    end_life(v.tmp, MOVED, e->p);
    out.loans = v.loans;
    set_result(fn, out, e->p);
    leave(fn, fn->out, e->p);
    end_if();
    restore(&now);
    F->dead = false;
    end_life(v.tmp, MOVED, e->p);
    if (good[0].t == t_void) return nothing();
    Var *x = new_temp(good[0].t, e->p);
    x->ptr = emit_offset(v.r, good[0].off);
    x->s.loans = v.loans;
    return (Val){x->t, var_load(x), x, v.loans};
}
static Val slice_expr(Node *e, bool mut, Pos p) {       // &xs[a..b]
    Place q = place(e->a);
    see_through(&q, e->p);
    if (q.t->k != K_LIST && q.t->k != K_ARRAY && q.t->k != K_SLICE) fail("E212", e->p, "%s has no parts to take a view of", q.t->name);
    Type *el = q.t->el;
    Var *held = hold(&q, p);
    int a = e->b->a ? i64_of(rvalue(e->b->a, t_u64)) : lit(0), b = e->b->b ? i64_of(rvalue(e->b->b, t_u64)) : -1;
    if (b >= 0 && (e->b->flag & F_INCLUSIVE)) b = emit_bin(B_ADD, R_I64, false, b, lit(1));
    let_go(held, p);
    Val whole = q.t->k == K_SLICE ? copy_out(q, p) : borrow(q, mut ? LOAN_MUT : LOAN_SHARED, p);
    whole = fit(whole, type_slice(el, mut), p);
    int buf = emit_load(M_PTR, false, whole.r, 0), len = emit_load(M_64, false, whole.r, 8);
    if (b < 0) b = len;
    crash_if(emit_bin(B_OR, R_I32, false, emit_cmp(B_UGT, a, b), emit_cmp(B_UGT, b, len)), p, "this range is outside the list");
    return slice_of(type_slice(el, mut), element(el, buf, a), emit_bin(B_SUB, R_I64, false, b, a), whole.loans, p);
}
static Val rvalue(Node *e, Type *want) {
    switch (e->k) {
    case E_INT: return number((i64)e->n, false, want, e->p);
    case E_FLOAT: {
        while (want && want->k == K_OPT) want = want->el;
        Type *t = want && want->k == K_FLOAT ? want : t_f64;
        int d = reg(regof(t));
        Ins *i = emit(O_FLOAT);
        i->d = d; i->reg = (u8)regof(t); i->f = e->f;
        return (Val){t, d, 0, {0}};
    }
    case E_CHAR: return (Val){t_char, truth((int)e->n), 0, {0}};
    case E_BOOL: return (Val){t_bool, truth((int)e->n), 0, {0}};
    case E_NEN: return (Val){.t = t_nen, .r = -1};
    case E_VOID: return nothing();
    case E_STR: return text_literal(e, want, e->p);
    case E_NAME: {
        if (lookup(e->s)) return copy_out(place(e), e->p);
        Env *n = env_find(F->env, e->s);
        if (n && n->is_n) return number(n->n < 0 ? (i64)(0 - (u64)n->n) : n->n, n->n < 0, want && want->k == K_INT ? want : t_i32, e->p);
        Node *d = find_item(e->s, e->p);
        if (d && d->k == D_CONST) {
            Type *t = d->type ? resolve(d->type, 0) : want && literal(d->a) ? want : 0;
            Fn *f = F;
            Val v = rvalue(d->a, t);
            F = f;
            return t ? fit(v, t, e->p) : v;
        }
        if (d && d->k == D_FN) {
            if (d->args.n || (d->flag & F_EXTERN)) fail("E100", e->p, "'%s' cannot be used as a value; wrap it in a closure", e->s);
            // Wrap it so that it accepts the unused environment every function value receives.
            Node *body = mem(sizeof *body), *c = mem(sizeof *c);
            *body = (Node){.k = E_CALL, .p = e->p, .a = e};
            for (int i = 0; i < d->params.n; ++i) { Node *a = mem(sizeof *a), *of = mem(sizeof *of); *of = (Node){.k = E_NAME, .p = e->p, .s = d->params.at[i]->s}; *a = (Node){.k = E_MOVE, .p = e->p, .a = of}; push(&body->list, d->params.at[i]->flag & F_MOVE || d->params.at[i]->type->k == TY_NAME ? a : of); }
            *c = (Node){.k = E_CLOSURE, .p = e->p, .params = d->params, .a = body, .type = d->type, .flag = F_ARROW};
            Val v = closure(c);
            Type **a = v.t->args;
            Buf b = {0};
            (void)b;
            Node *ty = mem(sizeof *ty);
            *ty = (Node){.k = TY_FN, .p = e->p, .a = d->type};
            for (int i = 0; i < d->params.n; ++i) push(&ty->list, d->params.at[i]->type);
            (void)a;
            return fit(v, resolve(ty, 0), e->p);
        }
        Type *bare = want;
        while (bare && bare->k == K_OPT) bare = bare->el;
        int tag = bare && bare->k == K_ENUM ? variant_of(bare->decl, e->s) : -1;
        if (tag >= 0) return make_variant(bare->decl, tag, bare->env, false, &(Nodes){0}, bare, e->p);
        if (d && d->k == D_STRUCT && !d->list.n) return build(d, 0, 0, 0, &d->list, true, &(Nodes){0}, want, e->p);
        for (Fn *f = F->up; f; f = f->up) for (int i = 0; i < f->live.n; ++i) if (f->live.at[i]->name == e->s && !f->live.at[i]->temp && F->inst && F->inst->fn->s == I("this closure")) fail("E107", e->p, "the closure does not capture '%s'. Add it between the bars: |[&%s]|", e->s, e->s);
        const char *near = nearest(e->s, false, e->p);
        if (near) fail("E033", e->p, "there is nothing called '%s' here. Did you mean '%s'?", e->s, near);
        fail("E033", e->p, "there is nothing called '%s' here", e->s);
    }
    case E_PATH: {
        Node *o = e->a;
        Type *t = 0;
        Env *self = env_find(F->env, o->s);
        Node *d = self && self->t ? self->t->decl : find_item(o->s, o->p);
        if (d && d->k == D_ENUM && variant_of(d, e->s) >= 0) return path_call(e, &(Nodes){0}, want, e->p);
        t = resolve(o, F->env);
        for (int i = 0; i < all_items.n; ++i) {         // an associated constant
            Node *b = all_items.at[i];
            Env *env = 0;
            if (b->k != D_BIND || !unify(b->type, t, &env, &b->args)) continue;
            for (int j = 0; j < b->list.n; ++j) if (b->list.at[j]->k == D_CONST && b->list.at[j]->s == e->s) { Type *ct = b->list.at[j]->type ? resolve(b->list.at[j]->type, env) : want; return fit(rvalue(b->list.at[j]->a, ct), ct, e->p); }
        }
        fail("E212", e->p, "%s has nothing called '%s'", t->name, e->s);
    }
    case E_FIELD: case E_INDEX: case E_DEREF:
        if (e->k == E_INDEX && e->b->k == E_RANGE) fail("E046", e->p, "part of a list is a view; write '&' before it");
        return copy_out(place(e), e->p);
    case E_MOVE: { Place p = place(e->a); return move_out(p, e->p); }
    case E_REF: {
        Node *a = e->a;
        bool mut = e->flag & F_MUT;
        if (a->k == E_STR && !mut && !(a->flag & F_FIXED)) return text_literal(a, t_text, e->p);
        if (a->k == E_INDEX && a->b->k == E_RANGE) return slice_expr(a, mut, e->p);
        Place p = a->k == E_NAME || is_place(a) ? place(a) : temp_place(rvalue(a, want && (want->k == K_REF) ? want->el : 0), a->p);
        if (e->flag & F_ALIAS) return borrow(p, LOAN_ALIAS + mut, e->p);
        if (mut && p.via == OWN && !p.v->s.mut && !p.v->temp && !p.v->captured) { explain(p.v->p, p.v->param ? "write 'mut %s' here to allow it" : "write 'lt mut %s' here to allow it", p.v->name); fail("E045", e->p, "'%s' is not declared 'mut', so it cannot be lent for changing", p.v->name); }
        return borrow(p, mut ? LOAN_MUT : LOAN_SHARED, e->p);
    }
    case E_UNARY: {
        if (e->s == I("!")) { Val v = rvalue(e->a, t_bool); if (v.t != t_bool) fail("E100", e->p, "'!' works on true and false, not %s", v.t->name); return (Val){t_bool, not(v.r), 0, {0}}; }
        if (e->s == I("-") && e->a->k == E_INT) return number((i64)e->a->n, true, want, e->p);
        Val v = rvalue(e->a, want);
        if (v.t->k == K_FLOAT && e->s == I("-")) return (Val){v.t, conv(C_NEG, regof(v.t), v.r), 0, {0}};
        if (v.t->k != K_INT) fail("E100", e->p, "'%s' works on numbers, not %s", e->s, v.t->name);
        if (e->s == I("~")) return (Val){v.t, wrap(v.t, emit_bin(B_XOR, regof(v.t), false, v.r, emit_int(regof(v.t), -1))), 0, {0}};
        if (!v.t->sign) fail("E421", e->p, "%s holds no negative numbers", v.t->name);
        return (Val){v.t, wrap(v.t, emit_bin(B_SUB, regof(v.t), true, emit_int(regof(v.t), 0), v.r)), 0, {0}};
    }
    case E_BINARY: return binary(e, want);
    case E_CAST: { Type *t = resolve(e->type, F->env); return cast(rvalue(e->a, literal(e->a) && t->k != K_CHAR && e->a->k != E_FLOAT ? t : 0), t, e->p); }
    case E_LIST: case E_FILL: return list_literal(e, want, e->p);
    case E_TUPLE: {
        while (want && want->k == K_OPT) want = want->el;
        Val *v = mem(sizeof *v * (size_t)(e->list.n + 1));
        Type **t = mem(sizeof *t * (size_t)(e->list.n + 1));
        for (int i = 0; i < e->list.n; ++i) {
            Type *w = want && want->k == K_TUPLE && i < want->nfields ? want->fields[i].t : 0;
            v[i] = rvalue(e->list.at[i], w);
            if (w) v[i] = fit(v[i], w, e->list.at[i]->p);
            if (v[i].t == t_nen || v[i].t == t_void) fail("E100", e->list.at[i]->p, "cannot tell what type this is");
            v[i] = keep(v[i], e->list.at[i]->p);
            t[i] = v[i].t;
        }
        Val out = temp(type_tuple(t, e->list.n), e->p);
        for (int i = 0; i < e->list.n; ++i) { store(t[i], out.r, out.t->fields[i].off, v[i]); out.loans = join_loans(out.loans, v[i].loans); given_away(&v[i], e->p); }
        out.tmp->s.loans = out.loans;
        return out;
    }
    case E_STRUCT: {
        Env *self = env_find(F->env, e->s);
        while (want && want->k == K_OPT) want = want->el;
        if (e->a) {                             // Enum::Variant { ... }
            Env *os = env_find(F->env, e->a->s);
            Node *d = os && os->t ? os->t->decl : find_item(e->a->s, e->a->p);
            int tag = variant_of(d, e->s);
            if (tag < 0) fail("E307", e->p, "%s has no variant '%s'", e->a->s, e->s);
            return make_variant(d, tag, os && os->t ? os->t->env : e->a->list.n ? resolve(e->a, F->env)->env : 0, true, &e->list, want, e->p);
        }
        Node *d = self && self->t ? self->t->decl : find_item(e->s, e->p);
        if (!d || d->k != D_STRUCT) {
            int tag = want && want->k == K_ENUM ? variant_of(want->decl, e->s) : -1;
            if (tag >= 0) return make_variant(want->decl, tag, want->env, true, &e->list, want, e->p);
            fail("E019", e->p, "there is no struct called '%s'", e->s);
        }
        return build(d, 0, 0, self && self->t ? self->t->env : 0, &d->list, true, &e->list, want, e->p);
    }
    case E_CALL: return call_expr(e, want);
    case E_CLOSURE: return closure(e);
    case E_PRINT: return print(e);
    case E_TRY: return try_expr(e, want);
    case E_SWALLOW: { Val v = rvalue(e->a, 0); keep(v, e->p); return nothing(); }
    case E_RANGE: fail("E100", e->p, "a range is used in for loops, patterns and views");
    default: return control(e, want, true);
    }
}

// ---- statements -------------------------------------------------------------------------
static void declare(Node *n) {
    if (n->flag & F_GLOBAL) fail("E104", n->p, "'^' makes a global, and a function's variables cannot become global");
    Type *t = n->type ? resolve(n->type, F->env) : 0;
    Val v;
    if (n->a) {
        v = rvalue(n->a, t);
        if (v.t == t_never) return;
        if (v.t == t_void && t != t_void) fail("E100", n->a->p, "this does not produce a value");
        if (t) v = fit(v, t, n->a->p);
        if (v.t == t_nen) fail("E100", n->a->p, "nen needs a type here, like lt %s: ?i32 = nen;", n->s ? n->s : "x");
    } else {
        if (!has_empty(t)) fail("E013", n->p, "%s has no empty value, so '%s' needs one here", t->name, n->s);
        if (n->type->k == TY_ARRAY && !(n->type->flag & F_FIXED)) {
            Node fill = {.k = E_FILL, .p = n->p, .a = n->type->b, .type = n->type->a};
            v = list_literal(&fill, t, n->p);
        } else if (scalar(t)) {
            if (t->k == K_FLOAT) { int d = reg(regof(t)); Ins *i = emit(O_FLOAT); i->d = d; i->reg = (u8)regof(t); v = (Val){t, d, 0, {0}}; }
            else v = (Val){t, emit_int(regof(t), 0), 0, {0}};
        } else { v = temp(t, n->p); emit_zero(v.r, t->size); }
    }
    if (n->b) {                                 // lt (a, b) = pair;
        if (v.t->k == K_OPT) fail("E022", n->a->p, "this may be nen. Use if let");
        static Node any = {.k = P_ANY};
        (void)any;
        Rows rows = {0};
        Node **r = mem(sizeof *r);
        *r = n->b;
        push(&rows, r);
        Buf ex = {0};
        if (gap(rows, &v.t, 1, &ex)) { put_bytes(&ex, "", 1); fail("E305", n->b->p, "this pattern does not cover %s. Use match or if let", ex.at); }
        v = keep(v, n->p);
        bind(n->b, var_place(v.tmp), v.t->k == K_REF ? BIND_COPY : BIND_MOVE, false);
        if (v.t->k != K_REF) end_life(v.tmp, MOVED, n->p);
        return;
    }
    if (v.t == t_void) return;
    Scope *here = F->scope, *lex = lexical();
    for (int i = 0; i < F->live.n; ++i) {
        Var *w = F->live.at[i];
        if (w->name == n->s && !w->temp && w->scope == lex) { explain(w->p, "it is first declared here"); fail("E021", n->p, "'%s' is already declared in this scope", n->s); }
    }
    F->scope = lex;
    Var *x = new_var(n->s, n->p, v.t);
    F->scope = here;
    x->s.mut = n->flag & F_MUT;
    x->s.konst = n->flag & F_CONST;
    x->once = n->flag & F_ONCE;
    x->linear = n->flag & F_LINEAR;
    x->s.isolated = n->flag & F_ISOLATED;
    x->s.frozen = n->flag & F_FROZEN;
    x->s.where = n->p;
    x->s.full = v.t->k == K_OPT && n->a && n->a->k != E_NEN && !n->type ? false : false;
    check_reach(v.loans, x, x->t, n->a ? n->a->p : n->p);
    x->s.loans = v.loans;
    var_store(x, v);
    given_away(&v, n->p);
    if (n->flag & F_PASS) {
        Node name = {.k = E_NAME, .p = n->p, .s = n->s};
        Scope *s = lex;
        if (s->res) { set_result(s, plain(x->t) ? copy_out(var_place(x), n->p) : move_out(var_place(x), n->p), n->p); return; }
        if (s->k == SC_FN || s->k == SC_LOOP) fail("E021", n->p, "a %s has no outer scope to declare '%s' in", kind_name(s), n->s);
        hoist(s, &name, n->p);
    }
}
static void assign(Node *n) {
    Var *named = n->a->k == E_NAME ? lookup(n->a->s) : 0;
    if (n->a->k == E_NAME && !named) fail("E033", n->a->p, "there is no variable called '%s'. Declare it with 'lt'", n->a->s);
    if (!is_place(n->a)) fail("E034", n->a->p, "this cannot be assigned to");
    if (n->s) {
        Place p = {.t = type_of(n->a)};
        if (p.t->k == K_REF && !p.t->alias) fail("E048", n->a->p, "'%s' is a reference; write '*%s' to change what it refers to", n->a->s ? n->a->s : "this", n->a->s ? n->a->s : "it");
        if (texty(p.t) && n->s == I("+")) {
            Node field = {.k = E_FIELD, .p = n->p, .a = n->a, .s = I("append")}, c = {.k = E_CALL, .p = n->p, .a = &field};
            push(&c.list, n->b);
            method(&c, 0);
            return;
        }
        if (!scalar(p.t)) {
            Node bin = {.k = E_BINARY, .p = n->p, .s = n->s, .a = n->a, .b = n->b}, set = {.k = S_ASSIGN, .p = n->p, .a = n->a, .b = &bin};
            assign(&set);
            return;
        }
        Val b = rvalue(n->b, p.t);
        p = place(n->a);
        use(&p, USE_WRITE, n->p);
        Val a = {p.t, place_load(&p), 0, {0}}, r = arithmetic(n->s, a, b, n->p);
        if (p.addr < 0 && p.slot >= 0) slot_set(p.slot, r.r);
        else store(p.t, p.addr, p.off, r);
        return;
    }
    bool full = named && named->s.full;
    if (full) named->s.full = false;
    Type *t = type_of(n->a);
    if (full) named->s.full = true;
    Val v = rvalue(n->b, t);
    if (v.t == t_never) return;
    // A variable whose value was moved away can be given a new one, except by code that runs later.
    bool refill = named && (named->s.life == MOVED || named->s.life == CONSUMED) && !named->once && !named->linear && !named->captured;
    for (Scope *s = F->scope; refill && s; s = s->up) if (s->k == SC_GUARD && named->scope->depth < s->depth) refill = false;
    if (t->k == K_REF && v.t != t && !fits(v.t, t) && (v.t == t->el || (v.t->k == K_INT && t->el->k == K_INT))) fail("E048", n->p, "'%s' is a reference; write '*%s = ...' to change what it refers to", n->a->s ? n->a->s : "this", n->a->s ? n->a->s : "it");
    v = keep(fit(v, t, n->b->p), n->b->p);
    if (named) named->s.full = false;
    if (refill) { named->s.life = ALIVE; named->s.loans = (Loans){0}; }
    Place p = place(n->a);
    if (named && named->linear) fail("E510", n->p, "'%s' must be consumed before it is replaced", named->name);
    Loans before = named ? named->s.loans : (Loans){0};
    if (named && p.via == OWN && !p.npath) named->s.loans = (Loans){0};
    use(&p, USE_WRITE, n->p);
    if (p.via == VIA_ALIAS_MUT && (owns(t) || t->k == K_ENUM || t->k == K_OPT || (holds_ref(t) && !(t->k == K_REF && t->alias)))) fail("E046", n->p, "only plain values can be written through an alias, and %s is not one", t->name);
    (void)before;
    if (holds_ref(t)) {
        if (p.via == OWN) {
            check_reach(v.loans, p.v, p.v->t, n->b->p);
            p.v->s.loans = p.npath ? join_loans(p.v->s.loans, v.loans) : v.loans;
        } else for (int i = 0; i < p.target.n; ++i) {
            Var *r = p.target.at[i].root;
            if (p.target.at[i].freeze) continue;
            check_reach(v.loans, r, t, n->b->p);
            r->s.loans = join_loans(r->s.loans, v.loans);
        }
    }
    if (owns(t) && !refill) emit_drop(t, place_ptr(&p));
    if (p.addr < 0 && p.slot >= 0) slot_set(p.slot, v.r);
    else store(t, place_ptr(&p), 0, v);
    given_away(&v, n->p);
}
static Var *named_var(Node *n) {
    Var *v = lookup(n->s);
    if (!v) fail("E033", n->p, "there is no variable called '%s'", n->s);
    return v;
}
static void statement(Node *n) {
    if (F->dead) { if (F->dead_at.file) explain(F->dead_at, "every path has already left by here"); fail("E022", n->p, "this can never run"); }
    push_scope(SC_TEMP, n->p);
    switch (n->k) {
    case S_LET: declare(n); break;
    case S_ASSIGN: assign(n); break;
    case S_PASS: passing(n); break;
    case S_EXPR: {
        Node *e = n->a;
        if (e->k == E_IF || e->k == E_MATCH || e->k == E_BLOCK || e->k == E_WHILE || e->k == E_FOR || e->k == E_LOOP) { control(e, 0, false); break; }
        Val v = rvalue(e, 0);
        if (v.t->k == K_ENUM && v.t->decl->s == I("Result") && e->k == E_CALL) fail("E320", e->p, "this can fail, and the result is ignored. Handle it with match, pass it on with '?!!', or drop it with '?_'");
        if (e->k != E_CALL && e->k != E_PRINT && e->k != E_TRY && e->k != E_SWALLOW && v.t != t_never) fail("E037", e->p, "this value is not used. To pass it out of the scope, write '!' before it");
        break;
    }
    case S_CONSUME: {
        if (n->a->k != E_NAME) fail("E092", n->a->p, "'$' ends a variable's life, so it needs a variable's name");
        Var *v = named_var(n->a);
        if (v->s.life == CONSUMED) { warn("W052", n->p, "'%s' was already consumed; this does nothing", v->name); break; }
        if (v->s.life == MOVED) check_live(v, n->p);
        if (v->captured) fail("E031", n->p, "'%s' belongs to the closure's owner", v->name);
        for (Scope *s = F->scope; s; s = s->up) if (s->k == SC_GUARD && v->scope->depth < s->depth) fail("E081", n->p, "a clean-up block cannot consume '%s', which ends with its scope", v->name);
        for (int i = 0; i < F->live.n; ++i) {
            Var *w = F->live.at[i];
            for (int j = 0; w != v && w->s.life == ALIVE && j < w->s.loans.n; ++j)
                if (w->s.loans.at[j].root == v && w->s.loans.at[j].kind != LOAN_ALIAS) { explain(w->p, "'%s' refers to it. Consume that first with '$%s;'", w->name, w->name); fail("E050", n->p, "'%s' cannot be consumed while something refers to it", v->name); }
        }
        drop_var(v);
        end_life(v, CONSUMED, n->p);
        break;
    }
    case S_MUT:
        for (int i = 0; i < n->list.n; ++i) {
            Var *v = named_var(n->list.at[i]);
            if (v->s.konst) { explain(v->p, "it is declared here"); fail("E030", n->list.at[i]->p, "'%s' is a constant and cannot become mutable", v->name); }
            if (v->param) fail("E102", n->list.at[i]->p, "a parameter becomes mutable in the signature: mut %s", v->name);
            if (v->scope != lexical() && !v->s.mut) { explain(v->p, "it belongs to an outer scope"); fail("E032", n->list.at[i]->p, "'%s' must be made mutable in its own scope, before this one opens", v->name); }
            check_live(v, n->p);
            v->s.mut = true;
        }
        break;
    case S_CONST:
        for (int i = 0; i < n->list.n; ++i) {
            Var *v = named_var(n->list.at[i]);
            check_use(v, 0, 0, USE_READ, n->list.at[i]->p);
            v->s.konst = true;
            v->s.mut = false;
        }
        break;
    case S_LOCK: {
        Var *v = named_var(n);
        check_live(v, n->p);
        if (has_loans(v)) fail("E070", n->p, "'%s' cannot be locked while something refers to it", v->name);
        if (n->flag & F_FROZEN) v->s.frozen = true; else v->s.isolated = true;
        v->s.where = n->p;
        break;
    }
    case S_GUARD: {
        Scope *here = F->scope;
        F->scope = lexical();
        Var *v = new_var("clean-up", n->p, 0);
        v->temp = true;
        v->guard = n->a;
        F->scope = here;
        // Check it now, so that mistakes are reported even if the scope never ends normally.
        Snapshot s = take_snapshot();
        Code *out = F->out, scratch = {0};
        F->out = &scratch;
        run_guard(v);
        F->out = out;
        restore(&s);
        break;
    }
    default: fail("E010", n->p, "this is not a statement");
    }
    end_scope();
}
static void statements(Nodes *list) { for (int i = 0; i < list->n; ++i) statement(list->at[i]); }

// ---- functions --------------------------------------------------------------------------
static void finish_fn(Var *res, Join *out, Type **ret, Pos p, bool declared) {
    end_scope();                                // everything but the result ends here
    if (!F->dead) {
        if (declared && *ret != t_void && res->s.life != ALIVE) fail("E101", p, "not every path through this function passes %s", (*ret)->name);
        if (!declared && res->t && res->t != t_void && res->s.life != ALIVE) fail("E101", p, "some paths through this function pass %s and others pass nothing", res->t->name);
        add_edge(out, p);
    }
    emit(O_END);
    if (!*ret) *ret = res->t ? res->t : t_void;
    Func *f = F->f;
    f->ret = (u8)regof(*ret);
    if (*ret == t_void) answer(-1);
    else if (!res->t || !out->edges.n) emit(O_TRAP);            // it never returns
    else if (scalar(*ret)) answer(var_load(res));
    else { layout(*ret); emit_copy(0, var_addr(res), (*ret)->size); answer(-1); }
    if (*ret == t_void || scalar(*ret)) f->params[0] = R_NONE;  // no room for a result is needed
}
static VEC(Inst *) instances;
static void lower_fn(Inst *in) {
    Node *n = in->fn;
    in->busy = true;
    enter(in->f);
    F->inst = in;
    F->env = in->env;
    F->trusted = n->p.file && n->p.file->text == std_source;
    Func *f = in->f;
    param(f, R_PTR);
    for (int i = 0; i < in->nparams; ++i) param(f, in->params[i] == t_void ? R_NONE : scalar(in->params[i]) ? regof(in->params[i]) : R_PTR);
    Join *out = new_join();
    push_scope(SC_HOLD, n->p);                  // the result outlives the function's own scope
    Var *res = new_var("the result", n->p, in->ret);
    Scope *s = push_scope(SC_FN, n->p);
    if (n->b) s->end = (int)n->b->f;
    res->temp = res->result = res->returned = true;
    res->s.life = UNSET;
    s->res = res;
    s->takes = true;
    s->expect = in->ret;
    s->out = out;
    op_label(O_BLOCK, out->label);
    for (int i = 0; i < in->nparams; ++i) {
        Node *a = n->params.at[i];
        Var *v = new_var(a->s, a->p, in->params[i]);
        v->param = true;
        v->s.mut = a->flag & F_MUT;
        if (scalar(v->t)) var_store(v, (Val){v->t, i + 1, 0, {0}});
        else v->ptr = i + 1;
        if (!holds_ref(v->t)) continue;
        Var *o = new_var(a->s, a->p, 0);
        o->origin = true; o->index = i; o->scope = 0; o->temp = true;
        add_loan(&v->s.loans, (Loan){.root = o, .kind = (u8)(v->t->alias ? LOAN_ALIAS : v->t->mut ? LOAN_MUT : LOAN_SHARED)});
    }
    if (n->flag & F_ARROW) {
        push_scope(SC_TEMP, n->a->p);
        Val v = rvalue(n->a, in->ret);
        if (v.t != t_void && v.t != t_never) set_result(s, v, n->a->p);
        end_scope();
    } else statements(&n->b->list);
    finish_fn(res, out, &in->ret, n->p, n->type != 0);
    F = F->up;
    in->busy = false;
    in->done = true;
}

// ---- chaos functions --------------------------------------------------------------------
// A chaos function is built twice: as written, and without checks and with float maths the
// optimiser may reorder. The runtime calls the second and compares a sample with the first.
// Neither may touch anything outside itself, so running one again is always possible.
bool chaos;
static void chaos_rules(Inst *in) {
    Node *n = in->fn;
    for (int i = 0; i < in->nparams; ++i) {
        Type *t = in->params[i];
        bool view = (t->k == K_REF || t->k == K_SLICE) && !t->mut && !t->alias && !holds_ref(t->el);
        if (!view && (!plain(t) || holds_ref(t) || t->k == K_CLOSURE)) fail("E120", n->params.at[i]->p, "a chaos function takes plain values and shared references, not %s", t->name);
    }
    if (in->ret->k != K_INT && in->ret->k != K_FLOAT && in->ret->k != K_BOOL && in->ret->k != K_CHAR) fail("E121", n->p, "a chaos function passes a number, bool or char, so that two runs can be compared");
}
static void go_between(Inst *to, const char *name) {        // void name(args, result)
    Func *f = add_func(name);
    enter(f);
    param(f, R_PTR); param(f, R_PTR);
    int *a = mem(sizeof *a * (size_t)(to->nparams + 1));
    for (int i = 0; i < to->nparams; ++i) a[i] = scalar(to->params[i]) ? load(to->params[i], 0, i * 8) : emit_load(M_PTR, false, 0, i * 8);
    int r = emit_call(to->f->name, regof(to->ret), to->nparams, a);
    store(to->ret, 1, 0, (Val){to->ret, r, 0, {0}});
    answer(-1);
    F = F->up;
}
static Inst *copy_inst(Inst *in, const char *suffix, bool fast) {
    Inst *c = mem(sizeof *c);
    *c = *in;
    c->f = add_func(fmt("%s.%s", in->f->name, suffix));
    c->f->relaxed = c->fast = fast;
    return c;
}
static void lower_chaos(Inst *in) {
    chaos_rules(in);
    if (!chaos) { lower_fn(in); return; }
    Inst *safe = copy_inst(in, "checked", false), *fast = copy_inst(in, "fast", true);
    lower_fn(safe);
    lower_fn(fast);
    const char *a = fmt("%s.go", safe->f->name), *b = fmt("%s.go", fast->f->name);
    go_between(safe, a);
    go_between(fast, b);
    Func *f = in->f;
    enter(f);
    param(f, R_NONE);
    for (int i = 0; i < in->nparams; ++i) param(f, scalar(in->params[i]) ? regof(in->params[i]) : R_PTR);
    f->ret = (u8)regof(in->ret);
    int args = slot_addr(new_slot(in->nparams * 8 + 8, 8, R_NONE)), out = slot_addr(new_slot(8, 8, R_NONE));
    for (int i = 0; i < in->nparams; ++i) if (scalar(in->params[i])) store(in->params[i], args, i * 8, (Val){in->params[i], i + 1, 0, {0}}); else emit_store(M_PTR, args, i * 8, i + 1);
    Type *t = in->ret;
    emit_call("emp_chaos", 0, 7, (int[]){fn_address(a), fn_address(b), args, out, const_text(in->fn->s, (int)strlen(in->fn->s) + 1), truth(t->k == K_FLOAT), truth(t->size)});
    answer(load(t, out, 0));
    F = F->up;
    in->done = true;
}
// Output and input would happen twice, so nothing a chaos function calls may do them.
static const char *outside(const char *name) {
    if (!strcmp(name, "emp_read_line") || !strcmp(name, "emp_clock")) return name + 4;
    static VEC(const char *) seen;
    for (int i = 0; i < seen.n; ++i) if (!strcmp(seen.at[i], name)) return 0;
    for (int i = 0; i < module.funcs.n; ++i) {
        Func *f = module.funcs.at[i];
        if (strcmp(f->name, name)) continue;
        if (f->external) return strncmp(name, "emp_", 4) ? name : 0;
        if (f->talks) return "print";
        push(&seen, name);
        VEC(Code *) todo = {0};
        push(&todo, f->code);
        for (int k = 0; k < todo.n; ++k) for (int j = 0; j < todo.at[k]->n; ++j) {
            Ins *in = &todo.at[k]->at[j];
            if (in->op == O_SUB) push(&todo, in->code);
            const char *hit = in->op == O_CALL || in->op == O_FNPTR ? outside(in->name) : 0;
            if (hit) return hit;
        }
        return 0;
    }
    return 0;
}
static Inst *instantiate(Node *fn, Env *env, Pos p) {
    for (int i = 0; i < instances.n; ++i) {
        Inst *in = instances.at[i];
        if (in->fn != fn) continue;
        bool same = true;
        for (Env *e = env; e && same; e = e->up) { Env *o = env_find(in->env, e->name); Env *mine = env_find(env, e->name); same = o && o->t == mine->t && o->n == mine->n; }
        if (same) return in;
    }
    static int depth;
    Inst *in = mem(sizeof *in);
    in->fn = fn;
    in->env = env;
    in->nparams = fn->params.n;
    in->params = mem(sizeof *in->params * (size_t)(fn->params.n + 1));
    int refs = 0;
    for (int i = 0; i < fn->params.n; ++i) {
        in->params[i] = resolve(fn->params.at[i]->type, env);
        layout(in->params[i]);
        refs += holds_ref(in->params[i]);
    }
    in->ret = fn->type ? fn->type->k == TY_NAME && fn->type->s == I("never") ? t_never : resolve(fn->type, env) : 0;
    if (in->ret) layout(in->ret);
    if (!in->ret && fn->flag & F_CHAOS) fail("E121", fn->p, "a chaos function needs a result type, like fn %s(...): f64", fn->s);
    if (fn->c) for (int j = 0; j < fn->c->list.n; ++j) {
        int hit = -1;
        for (int i = 0; i < fn->params.n; ++i) if (fn->params.at[i]->s == fn->c->list.at[j]->s) hit = i;
        if (hit < 0) fail("E040", fn->c->list.at[j]->p, "there is no parameter called '%s'", fn->c->list.at[j]->s);
        in->from |= 1u << hit;
    } else if (!in->ret || holds_ref(in->ret)) {
        if (in->ret && refs > 1 && !(fn->flag & F_EXTERN)) fail("E040", fn->type->p, "this returns a reference; say which parameter it comes from: %s from name", in->ret->name);
        for (int i = 0; refs == 1 && i < fn->params.n; ++i) if (holds_ref(in->params[i])) in->from |= 1u << i;
    }
    push(&instances, in);
    if (fn->flag & F_EXTERN) {
        bool seen = false;
        for (int i = 0; i < module.funcs.n; ++i) if (module.funcs.at[i]->external && !strcmp(module.funcs.at[i]->name, fn->s)) { in->f = module.funcs.at[i]; seen = true; }
        if (!in->ret) in->ret = t_void;
        if (!seen) {
            in->f = add_func(fn->s);
            in->f->external = true;
            in->f->params = mem((size_t)fn->params.n + 2);
            if (in->ret != t_void && !scalar(in->ret)) in->f->params[in->f->nparams++] = R_PTR;
            for (int i = 0; i < in->nparams; ++i) in->f->params[in->f->nparams++] = (u8)(scalar(in->params[i]) ? regof(in->params[i]) : R_PTR);
            in->f->ret = (u8)regof(in->ret);
        }
        in->done = true;
        return in;
    }
    if (!fn->b && !fn->a) fail("E203", p, "'%s' is only declared, not written", fn->s);
    in->f = add_func(fmt("%s.%d", fn->s, instances.n));
    if (++depth > 200) fail("E211", p, "'%s' needs endlessly many versions of itself", fn->s);
    if (!in->ret && !(fn->flag & F_CHAOS)) lower_fn(in);                 // its result type is found by reading its body
    --depth;
    return in;
}

static void check_binds(void) {
    for (int i = 0; i < all_items.n; ++i) {
        Node *b = all_items.at[i];
        if (b->k != D_BIND || !b->a) continue;
        Node *c = find_item(b->a->s, b->a->p);
        if (!c) { if (!b->p.file || b->a->s == I("Copy") || b->a->s == I("Display")) continue; fail("E019", b->a->p, "there is no contract called '%s'", b->a->s); }
        if (c->k != D_CONTRACT) fail("E019", b->a->p, "'%s' is not a contract", b->a->s);
        for (int j = 0; j < c->list.n; ++j) {
            Node *need = c->list.at[j], *have = 0;
            for (int k = 0; k < b->list.n; ++k) if (b->list.at[k]->s == need->s && b->list.at[k]->k == need->k) have = b->list.at[k];
            if (!have && need->k == D_FN && !need->b && !need->a) { explain(need->p, "it is required here"); fail("E203", b->p, "this does not define '%s', which %s requires", need->s, c->s); }
            if (!have && need->k == D_TYPE) { explain(need->p, "it is required here"); fail("E210", b->p, "this does not say what '%s' is, which %s requires", need->s, c->s); }
            if (have && need->k == D_FN && have->params.n != need->params.n) { explain(need->p, "the contract declares it here"); fail("E203", have->p, "'%s' takes %d value%s in %s", need->s, need->params.n, need->params.n == 1 ? "" : "s", c->s); }
        }
    }
}
void compile(File *main, bool tests) {
    main_file = main;
    types_init();
    static File std = {"std", 0};
    std.text = std_source;
    Nodes lib = {0}, items = {0};
    parse_file(&std, &lib);
    add_items(&lib);
    parse_file(main, &items);
    add_items(&items);
    check_binds();
    Func *start = add_func("emp_main");
    start->exported = true;
    start->ret = R_I32;
    enter(start);
    F->env = 0;
    static Inst root;
    static Node root_fn;
    root.fn = &root_fn;
    root_fn.s = I("main");
    F->inst = &root;
    push_scope(SC_FN, (Pos){main, 0, 1});
    int code = -1;
    if (tests) {
        int count = 0;
        for (int i = 0; i < items.n; ++i) {
            Node *t = items.at[i];
            if (t->k != D_FN || !(t->flag & F_TEST)) continue;
            Inst *in = instantiate(t, 0, t->p);
            say(fmt("test %s ... ", t->s));
            emit_call(in->f->name, 0, 0, 0);
            say("ok\n");
            ++count;
        }
        say(fmt("%d test%s passed\n", count, count == 1 ? "" : "s"));
    } else {
        Node *m = find_item(I("main"), (Pos){main, 0, 0});
        if (!m || m->k != D_FN) fail("E038", (Pos){main, 0, 1}, "a program starts at fn main()");
        Inst *in = instantiate(m, 0, m->p);
        if (in->ret && in->ret != t_void && in->ret->k != K_INT) fail("E038", m->p, "main passes an integer exit code, or nothing");
        if (in->nparams > 1 || (in->nparams == 1 && in->params[0] != type_list(t_str))) fail("E038", m->p, "main takes no parameters, or args: [string]");
        int args[1];
        if (in->nparams) { args[0] = slot_addr(new_slot(24, 8, R_NONE)); emit_call("emp_args", 0, 1, args); }
        code = emit_call(in->f->name, in->ret ? regof(in->ret) : 0, in->nparams, args);
        if (code >= 0 && regof(in->ret) == R_I64) code = conv(C_TRUNC, R_I32, code);
    }
    answer(code >= 0 ? code : truth(0));
    F = 0;
    for (int i = 0; i < items.n; ++i) {         // check code that nothing calls
        Node *n = items.at[i];
        if (n->k == D_FN && !n->args.n && !(n->flag & F_EXTERN)) { bool ok = true; for (int k = 0; k < n->params.n; ++k) ok &= n->params.at[k]->type != 0; if (ok) { static Fn none; F = &none; instantiate(n, 0, n->p); } }
        if (n->k == D_BIND && !n->args.n) {
            Method m;
            Type *t = resolve(n->type, 0);
            for (int k = 0; k < n->list.n; ++k) if (n->list.at[k]->k == D_FN && !n->list.at[k]->args.n && find_method(t, n->list.at[k]->s, &m) && m.fn == n->list.at[k]) { static Fn none; F = &none; instantiate(m.fn, m.env, m.fn->p); }
        }
    }
    F = 0;
    for (int i = 0; i < instances.n; ++i) if (!instances.at[i]->done && !instances.at[i]->busy) { if (instances.at[i]->fn->flag & F_CHAOS) lower_chaos(instances.at[i]); else lower_fn(instances.at[i]); }
    for (int i = 0; i < instances.n; ++i) if (instances.at[i]->fn->flag & F_CHAOS) {
        const char *hit = outside(chaos ? fmt("%s.checked", instances.at[i]->f->name) : instances.at[i]->f->name);
        if (hit) fail("E122", instances.at[i]->fn->p, "a chaos function may run twice, so it cannot use %s", hit);
    }
}

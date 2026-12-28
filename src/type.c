#include "emp.h"

Type *t_void, *t_never, *t_nen, *t_bool, *t_char, *t_i32, *t_i64, *t_u64, *t_f64, *t_str, *t_text;
Nodes all_items;

// Types are shared: two types are equal exactly when their pointers are.
static struct { const char *name; Type *t; } table[1 << 14];
static Type *shared(const char *name, bool *fresh) {
    name = intern(name, strlen(name));
    size_t h = ((size_t)name >> 4) * 2654435761u % (sizeof table / sizeof *table);
    while (table[h].name && table[h].name != name) h = (h + 1) % (sizeof table / sizeof *table);
    *fresh = !table[h].name;
    if (*fresh) {
        table[h].name = name;
        table[h].t = mem(sizeof(Type));
        table[h].t->name = name;
    }
    return table[h].t;
}
static Type *simple(TypeKind k, const char *name, int bits, bool sign) {
    bool fresh;
    Type *t = shared(name, &fresh);
    if (fresh) { t->k = k; t->bits = bits; t->sign = sign; }
    return t;
}
Type *type_int(int bits, bool sign) { return simple(K_INT, fmt("%c%d", sign ? 'i' : 'u', bits), bits, sign); }
static Type *around(TypeKind k, const char *name, Type *el) {
    bool fresh;
    Type *t = shared(name, &fresh);
    if (fresh) { t->k = k; t->el = el; }
    return t;
}
Type *type_ref(Type *el, bool mut, bool alias) {
    Type *t = around(K_REF, fmt("&%s%s%s%s", mut ? "mut" : "", alias ? "@" : "", mut || alias ? " " : "", el->name), el);
    t->mut = mut;
    t->alias = alias;
    return t;
}
Type *type_slice(Type *el, bool mut) { Type *t = around(K_SLICE, fmt("&%s[%s]", mut ? "mut " : "", el->name), el); t->mut = mut; return t; }
Type *type_list(Type *el) { return around(K_LIST, fmt("[]%s", el->name), el); }
Type *type_opt(Type *el) { return around(K_OPT, fmt("?%s", el->name), el); }
Type *type_heap(Type *el) { return around(K_HEAP, fmt("Heap<%s>", el->name), el); }
Type *type_array(Type *el, i64 n) { Type *t = around(K_ARRAY, fmt("[~%lld; %s]", (long long)n, el->name), el); t->n = n; return t; }
static Type *type_ptr(Type *el, bool mut) { Type *t = around(K_PTR, fmt("*%s%s", mut ? "mut " : "", el->name), el); t->mut = mut; return t; }
static const char *joined(Type **a, int n) {
    Buf b = {0};
    for (int i = 0; i < n; ++i) put(&b, "%s%s", i ? ", " : "", a[i]->name);
    put_bytes(&b, "", 1);
    return b.at;
}
Type *type_tuple(Type **a, int n) {
    bool fresh;
    Type *t = shared(fmt("(%s)", joined(a, n)), &fresh);
    if (!fresh) return t;
    t->k = K_TUPLE;
    t->fields = mem(sizeof(Field) * (size_t)(n + 1));
    t->nfields = n;
    for (int i = 0; i < n; ++i) t->fields[i] = (Field){intern(fmt("%d", i), strlen(fmt("%d", i))), a[i], 0, 0};
    return t;
}
static Type *type_fn(Type **a, int n, Type *ret) {
    bool fresh;
    Type *t = shared(fmt("fn(%s)%s%s", joined(a, n), ret == t_void ? "" : ": ", ret == t_void ? "" : ret->name), &fresh);
    if (fresh) { t->k = K_FN; t->args = a; t->nargs = n; t->ret = ret; }
    return t;
}
Type *type_closure(Node *n, Field *caps, int ncaps, Type **params, int nparams, Type *ret) {
    static int ids;
    bool fresh;
    Type *t = shared(fmt("closure#%d", ++ids), &fresh);
    t->k = K_CLOSURE;
    t->decl = n;
    t->fields = caps;
    t->nfields = ncaps;
    t->args = params;
    t->nargs = nparams;
    t->ret = ret;
    return t;
}
Type *type_named(Node *decl, Type **args, int n, const i64 *ns) {
    Buf b = {0};
    put(&b, "%s", decl->s);
    for (int i = 0; i < n; ++i) {
        put(&b, i ? ", " : "<");
        if (args[i]) put(&b, "%s", args[i]->name); else put(&b, "%lld", (long long)ns[i]);
    }
    put(&b, n ? ">" : "");
    put_bytes(&b, "", 1);
    bool fresh;
    Type *t = shared(b.at, &fresh);
    if (!fresh) return t;
    t->k = decl->k == D_ENUM ? K_ENUM : K_STRUCT;
    t->decl = decl;
    t->args = args;
    t->nargs = n;
    for (int i = 0; i < n; ++i) {
        Env *e = bind_env(t->env, decl->args.at[i]->s, args[i]);
        if (!args[i]) { e->is_n = true; e->n = ns[i]; }
        t->env = e;
    }
    return t;
}
void types_init(void) {
    t_void = simple(K_VOID, "_", 0, 0);
    t_never = simple(K_NEVER, "never", 0, 0);
    t_nen = simple(K_NEN, "nen", 0, 0);
    t_bool = simple(K_BOOL, "bool", 8, 0);
    t_char = simple(K_CHAR, "char", 8, 0);
    t_i32 = type_int(32, true);
    t_i64 = type_int(64, true);
    t_u64 = type_int(64, false);
    t_f64 = simple(K_FLOAT, "f64", 64, true);
    t_str = type_list(t_char);
    t_text = type_slice(t_char, false);
}

Env *bind_env(Env *up, const char *name, Type *t) {
    Env *e = mem(sizeof *e);
    *e = (Env){name, t, 0, false, up};
    return e;
}
Env *env_find(Env *e, const char *name) {
    while (e && e->name != name) e = e->up;
    return e;
}
void add_items(Nodes *items) {
    for (int i = 0; i < items->n; ++i) {
        Node *n = items->at[i];
        if (n->s && n->k != D_BIND)
            for (int j = 0; j < all_items.n; ++j) {
                Node *o = all_items.at[j];
                if (o->k == D_BIND || o->s != n->s) continue;
                if (o->p.file->text == std_source) continue;    // see find_item
                explain(o->p, "it is first declared here");
                fail("E021", n->p, "'%s' is declared twice", n->s);
            }
        push(&all_items, n);
    }
}
// A program may use a name the library also uses. Each side then sees its own.
static bool from_std(Pos p) { return p.file && p.file->text == std_source; }
Node *find_item(const char *name, Pos from) {
    Node *found = 0;
    for (int i = 0; i < all_items.n; ++i) {
        Node *n = all_items.at[i];
        if (n->k == D_BIND || n->s != name) continue;
        if (from_std(n->p) == from_std(from)) return n;
        found = n;
    }
    return found;
}
Node *find_const(const char *name, Pos from) { Node *n = find_item(name, from); return n && n->k == D_CONST ? n : 0; }

i64 const_int(Node *e, Env *env) {
    if (e->k == E_INT || e->k == E_CHAR) return (i64)e->n;
    if (e->k == E_NAME || (e->k == TY_NAME && !e->list.n)) {
        Env *v = env_find(env, e->s);
        if (v && v->is_n) return v->n;
        Node *c = find_const(e->s, e->p);
        if (c) return const_int(c->a, 0);
    }
    if (e->k == E_CAST) return const_int(e->a, env);
    if (e->k == E_BLOCK && e->list.n == 1 && e->list.at[0]->k == S_EXPR) return const_int(e->list.at[0]->a, env);
    if (e->k == E_UNARY && e->s == I("-")) return -const_int(e->a, env);
    if (e->k == E_BINARY) {
        i64 a = const_int(e->a, env), b = const_int(e->b, env);
        switch (e->s[0]) {
        case '+': return a + b;
        case '-': return a - b;
        case '*': return a * b;
        case '/': if (b) return a / b; break;
        case '%': if (b) return a % b; break;
        case '<': if (e->s[1] == '<') return (i64)((u64)a << (b & 63)); break;
        }
    }
    fail("E130", e->p, "this must be a number known while compiling");
}

static Type *primitive(const char *s) {
    if ((s[0] == 'i' || s[0] == 'u') && s[1] >= '1' && s[1] <= '9') {
        int n = 0;
        const char *c = s + 1;
        for (; *c >= '0' && *c <= '9' && n < 1000; ++c) n = n * 10 + (*c - '0');
        if (!*c && n >= 1 && n <= 64) return type_int(n, s[0] == 'i');
        return 0;
    }
    if (s == I("usize")) return t_u64;
    if (s == I("isize")) return t_i64;
    if (s == I("bool")) return t_bool;
    if (s == I("char")) return t_char;
    if (s == I("string")) return t_str;
    if (s == I("f32")) return simple(K_FLOAT, "f32", 32, true);
    if (s == I("f64")) return t_f64;
    return 0;
}

Type *resolve(Node *n, Env *env) {
    switch (n->k) {
    case TY_VOID: return t_void;
    case TY_OPT: {
        Type *el = resolve(n->a, env);
        if (el->k == K_OPT) fail("E019", n->p, "a value is voidable once; '?%s' is enough", el->el->name);
        return type_opt(el);
    }
    case TY_REF: {
        Type *el = resolve(n->a, env);
        return type_ref(el, n->flag & F_MUT, n->flag & F_ALIAS);
    }
    case TY_SLICE: return type_slice(resolve(n->a, env), n->flag & F_MUT);
    case TY_LIST: return type_list(resolve(n->a, env));
    case TY_PTR: return type_ptr(n->a->k == TY_NAME && n->a->s == I("Void") ? type_int(8, false) : resolve(n->a, env), n->flag & F_MUT);
    case TY_ARRAY: {
        Type *el = resolve(n->a, env);
        if (!(n->flag & F_FIXED)) return type_list(el);
        i64 len = const_int(n->b, env);
        if (len < 0 || len > 1 << 28) fail("E130", n->b->p, "%lld is not a usable length", (long long)len);
        return type_array(el, len);
    }
    case TY_TUPLE: {
        Type **a = mem(sizeof *a * (size_t)(n->list.n + 1));
        for (int i = 0; i < n->list.n; ++i) a[i] = resolve(n->list.at[i], env);
        return type_tuple(a, n->list.n);
    }
    case TY_FN: {
        Type **a = mem(sizeof *a * (size_t)(n->list.n + 1));
        for (int i = 0; i < n->list.n; ++i) a[i] = resolve(n->list.at[i], env);
        return type_fn(a, n->list.n, n->a ? resolve(n->a, env) : t_void);
    }
    case TY_ASSOC: {
        Env *e = env_find(env, n->s);
        if (n->a->s == I("Self") && e && e->t) return e->t;
        Type *t = resolve(n->a, env);
        for (int i = 0; i < all_items.n; ++i) {
            Node *b = all_items.at[i];
            Env *be = 0;
            if (b->k != D_BIND || !unify(b->type, t, &be, &b->args)) continue;
            for (int j = 0; j < b->list.n; ++j)
                if (b->list.at[j]->k == D_TYPE && b->list.at[j]->s == n->s) return resolve(b->list.at[j]->type, be);
        }
        fail("E210", n->p, "%s has no associated type '%s'", t->name, n->s);
    }
    case TY_NAME: {
        Env *e = env_find(env, n->s);
        if (e && e->t) return e->t;
        Type *p = primitive(n->s);
        if (p) return p;
        if (n->s == I("Heap")) {
            if (n->list.n != 1) fail("E019", n->p, "Heap holds one value, like Heap<Node>");
            return type_heap(resolve(n->list.at[0], env));
        }
        Node *d = find_item(n->s, n->p);
        if (d && d->k == D_TYPE) {
            Type *base = resolve(d->type, 0);
            if (!(d->flag & F_STRICT)) return base;
            bool fresh;                         // same behaviour, separate identity
            Type *t = shared(d->s, &fresh);
            if (fresh) { *t = *base; t->name = d->s; t->strict = true; }
            return t;
        }
        if (!d || (d->k != D_STRUCT && d->k != D_ENUM)) {
            if ((n->s[0] == 'i' || n->s[0] == 'u') && n->s[1] >= '1' && n->s[1] <= '9') fail("E019", n->p, "integers have 1 to 64 bits; '%s' is not supported", n->s);
            if (d && d->k == D_CONTRACT) fail("E019", n->p, "'%s' is a contract. Write a type parameter that meets it: <T: %s>", n->s, n->s);
            fail("E019", n->p, "there is no type called '%s'", n->s);
        }
        if (n->list.n != d->args.n) fail("E019", n->p, "%s takes %d type argument%s, not %d", d->s, d->args.n, d->args.n == 1 ? "" : "s", n->list.n);
        Type **a = mem(sizeof *a * (size_t)(d->args.n + 1));
        i64 *ns = mem(sizeof *ns * (size_t)(d->args.n + 1));
        for (int i = 0; i < d->args.n; ++i) {
            if (d->args.at[i]->flag & F_CONST) ns[i] = const_int(n->list.at[i], env);
            else a[i] = resolve(n->list.at[i], env);
        }
        return type_named(d, a, d->args.n, ns);
    }
    default: fail("E019", n->p, "this is not a type");
    }
}

static int up(int n, int a) { return (n + a - 1) / a * a; }
static int place_fields(Field *f, int n, int at, int *align) {
    for (int i = 0; i < n; ++i) {
        layout(f[i].t);
        at = up(at, f[i].t->align);
        f[i].off = at;
        at += f[i].t->size;
        if (f[i].t->align > *align) *align = f[i].t->align;
    }
    return at;
}
static Field *declared(Node *decl, Env *env) {
    Field *f = mem(sizeof *f * (size_t)(decl->list.n + 1));
    for (int i = 0; i < decl->list.n; ++i) f[i] = (Field){decl->list.at[i]->s, resolve(decl->list.at[i]->type, env), 0, decl->list.at[i]};
    return f;
}
void layout(Type *t) {
    if (t->laid) return;
    if (t->laying) fail("E018", t->decl ? t->decl->p : (Pos){0}, "%s contains itself, so it has no size. Put the inner one in ?Heap<%s>", t->name, t->name);
    t->laying = true;
    int size = 0, align = 1;
    switch (t->k) {
    case K_VOID: case K_NEVER: case K_NEN: break;
    case K_BOOL: case K_CHAR: size = 1; break;
    case K_INT: size = align = t->bits <= 8 ? 1 : t->bits <= 16 ? 2 : t->bits <= 32 ? 4 : 8; break;
    case K_FLOAT: size = align = t->bits / 8; break;
    case K_REF: case K_HEAP: case K_PTR: case K_FN: size = align = 8; break;
    case K_SLICE: size = 16; align = 8; break;
    case K_LIST: size = 24; align = 8; break;
    case K_ARRAY: layout(t->el); size = (int)t->n * t->el->size; align = t->el->align; break;
    case K_OPT: layout(t->el); align = t->el->align; size = align + t->el->size; break;
    case K_STRUCT: if (!t->fields) { t->fields = declared(t->decl, t->env); t->nfields = t->decl->list.n; }  // fallthrough
    case K_TUPLE: case K_CLOSURE: size = place_fields(t->fields, t->nfields, 0, &align); break;
    case K_ENUM:
        t->nvariants = t->decl->list.n;
        t->variants = mem(sizeof *t->variants * (size_t)(t->nvariants + 1));
        for (int i = 0; i < t->nvariants; ++i) {
            Node *v = t->decl->list.at[i];
            t->variants[i] = (Variant){v->s, declared(v, t->env), v->list.n, v};
            int end = place_fields(t->variants[i].fields, v->list.n, 4, &align);     // the tag comes first
            if (end > size) size = end;
        }
        if (size < 4) size = 4;
        if (align < 4) align = 4;
        break;
    }
    t->size = up(size, align);
    t->align = align;
    t->laid = true;
    t->laying = false;
}
bool scalar(Type *t) {
    switch (t->k) {
    case K_BOOL: case K_CHAR: case K_INT: case K_FLOAT: case K_REF: case K_HEAP: case K_PTR: case K_FN: return true;
    default: return false;
    }
}

// Asks a question of a type and everything stored inside it. `path` stops at types that
// contain themselves; only the outermost answer is remembered, because the inner ones may
// have been cut short.
typedef struct Path { Type *t; struct Path *up; } Path;
static bool inside(Type *t, bool (*ask)(Type *), bool heap, Path *up) {
    for (Path *p = up; p; p = p->up) if (p->t == t) return false;
    if (ask(t)) return true;
    Path here = {t, up};
    switch (t->k) {
    case K_ARRAY: case K_OPT: return inside(t->el, ask, heap, &here);
    case K_LIST: case K_HEAP: return heap && inside(t->el, ask, heap, &here);
    case K_STRUCT:
        if (!t->fields) { t->fields = declared(t->decl, t->env); t->nfields = t->decl->list.n; }    // fallthrough
    case K_TUPLE: case K_CLOSURE:
        for (int i = 0; i < t->nfields; ++i) if (inside(t->fields[i].t, ask, heap, &here)) return true;
        return false;
    case K_ENUM:
        for (int i = 0; i < t->decl->list.n; ++i) {
            Field *f = declared(t->decl->list.at[i], t->env);
            for (int j = 0; j < t->decl->list.at[i]->list.n; ++j) if (inside(f[j].t, ask, heap, &here)) return true;
        }
        return false;
    default: return false;
    }
}
static bool remember(signed char *memo, Type *t, bool (*ask)(Type *), bool heap) {
    if (!*memo) *memo = inside(t, ask, heap, 0) ? 1 : -1;
    return *memo > 0;
}
static bool ask_owns(Type *t) { return t->k == K_LIST || t->k == K_HEAP || find_hook(t, 0); }
static bool ask_ref(Type *t) { return t->k == K_REF || t->k == K_SLICE; }
static bool ask_hook(Type *t) { return find_hook(t, 0); }
static bool ask_unique(Type *t) { return (t->k == K_REF && t->mut && !t->alias) || (t->k == K_SLICE && t->mut); }
static bool ask_alias(Type *t) { return t->k == K_REF && t->alias; }
bool owns(Type *t) { return remember(&t->owns, t, ask_owns, false); }
bool holds_ref(Type *t) { return remember(&t->holds_ref, t, ask_ref, true); }
bool has_hook(Type *t) { return remember(&t->hooks, t, ask_hook, true); }
bool holds_alias(Type *t) { return holds_ref(t) && inside(t, ask_alias, true, 0); }
bool plain(Type *t) { return !owns(t) && !(holds_ref(t) && inside(t, ask_unique, true, 0)); }

// Matches a written type against a real one, binding type parameters on the way.
bool unify(Node *n, Type *t, Env **env, Nodes *g) {
    switch (n->k) {
    case TY_NAME:
        for (int i = 0; g && i < g->n; ++i) {
            if (g->at[i]->s != n->s || (g->at[i]->flag & F_CONST)) continue;
            Env *e = env_find(*env, n->s);
            if (e) return e->t == t;
            *env = bind_env(*env, n->s, t);
            return true;
        }
        if (n->s == I("Heap") && n->list.n == 1) return t->k == K_HEAP && unify(n->list.at[0], t->el, env, g);
        if (n->list.n) {
            if ((t->k != K_STRUCT && t->k != K_ENUM) || t->decl->s != n->s || t->nargs != n->list.n) return false;
            for (int i = 0; i < n->list.n; ++i) {
                if (t->args[i]) { if (!unify(n->list.at[i], t->args[i], env, g)) return false; continue; }
                i64 have = env_find(t->env, t->decl->args.at[i]->s)->n;
                Node *a = n->list.at[i];
                bool param = false;
                for (int j = 0; g && j < g->n; ++j) param |= g->at[j]->s == a->s && (g->at[j]->flag & F_CONST);
                Env *e = param ? env_find(*env, a->s) : 0;
                if (param && !e) { *env = bind_env(*env, a->s, 0); (*env)->is_n = true; (*env)->n = have; }
                else if (const_int(a, *env) != have) return false;
            }
            return true;
        }
        return resolve(n, *env) == t;
    case TY_LIST: return t->k == K_LIST && unify(n->a, t->el, env, g);
    case TY_OPT: return t->k == K_OPT && unify(n->a, t->el, env, g);
    case TY_REF: return t->k == K_REF && t->mut == !!(n->flag & F_MUT) && t->alias == !!(n->flag & F_ALIAS) && unify(n->a, t->el, env, g);
    case TY_SLICE: return t->k == K_SLICE && t->mut == !!(n->flag & F_MUT) && unify(n->a, t->el, env, g);
    case TY_PTR: return t->k == K_PTR && unify(n->a, t->el, env, g);
    case TY_ARRAY:
        if (!(n->flag & F_FIXED)) return t->k == K_LIST && unify(n->a, t->el, env, g);
        if (t->k != K_ARRAY || !unify(n->a, t->el, env, g)) return false;
        for (int j = 0; g && j < g->n; ++j)
            if (g->at[j]->s == n->b->s && (g->at[j]->flag & F_CONST) && !env_find(*env, n->b->s)) {
                *env = bind_env(*env, n->b->s, 0);
                (*env)->is_n = true;
                (*env)->n = t->n;
                return true;
            }
        return const_int(n->b, *env) == t->n;
    case TY_TUPLE:
        if (t->k != K_TUPLE || t->nfields != n->list.n) return false;
        for (int i = 0; i < n->list.n; ++i) if (!unify(n->list.at[i], t->fields[i].t, env, g)) return false;
        return true;
    case TY_FN:
        if ((t->k != K_FN && t->k != K_CLOSURE) || t->nargs != n->list.n) return false;
        for (int i = 0; i < n->list.n; ++i) if (!unify(n->list.at[i], t->args[i], env, g)) return false;
        return n->a ? unify(n->a, t->ret, env, g) : t->ret == t_void;
    default: return resolve(n, *env) == t;
    }
}

// ---- behaviour attached with `bind` -----------------------------------------------------
static bool bind_matches(Node *b, Type *t, Env **env) {
    if (b->k != D_BIND) return false;
    *env = 0;
    if (b->type->k == TY_NAME && !b->args.n && !b->type->list.n) {      // quick answer for the common case
        if (t->k == K_STRUCT || t->k == K_ENUM) { if (t->decl != find_item(b->type->s, b->type->p) && t->decl->s != b->type->s) return false; }
        else if (b->type->s != t->name && !find_item(b->type->s, b->type->p) && resolve(b->type, 0) != t) return false;
    }
    if (!unify(b->type, t, env, &b->args)) return false;
    *env = bind_env(*env, I("Self"), t);
    for (int i = 0; i < b->list.n; ++i)
        if (b->list.at[i]->k == D_TYPE) *env = bind_env(*env, b->list.at[i]->s, resolve(b->list.at[i]->type, *env));
    return true;
}
bool find_method(Type *t, const char *name, Method *out) {
    for (int i = 0; i < all_items.n; ++i) {
        Node *b = all_items.at[i];
        if (b->k != D_BIND) continue;
        for (int j = 0; j < b->list.n; ++j) {
            if (b->list.at[j]->k != D_FN || b->list.at[j]->s != name) continue;
            if (bind_matches(b, t, &out->env)) { out->bind = b; out->fn = b->list.at[j]; return true; }
        }
    }
    for (int i = 0; i < all_items.n; ++i) {     // a contract's own version
        Node *b = all_items.at[i];
        Node *c = b->k == D_BIND && b->a ? find_item(b->a->s, b->a->p) : 0;
        if (!c || c->k != D_CONTRACT) continue;
        for (int j = 0; j < c->list.n; ++j) {
            Node *f = c->list.at[j];
            if (f->k == D_FN && f->s == name && (f->b || f->a) && bind_matches(b, t, &out->env)) { out->bind = b; out->fn = f; return true; }
        }
    }
    return false;
}
Node *find_hook(Type *t, Env **env) {
    if (t->k != K_STRUCT && t->k != K_ENUM) return 0;
    for (int i = 0; i < all_items.n; ++i) {
        Env *e;
        Node *b = all_items.at[i];
        if (b->k == D_BIND && b->b && bind_matches(b, t, &e)) { if (env) *env = e; return b->b; }
    }
    return 0;
}
bool bound_to(Type *t, const char *contract, Env **env) {
    for (int i = 0; i < all_items.n; ++i) {
        Env *e;
        Node *b = all_items.at[i];
        if (b->k == D_BIND && b->a && b->a->s == contract && bind_matches(b, t, &e)) { if (env) *env = e; return true; }
    }
    if (contract == I("Copy")) return plain(t);
    if (contract == I("Sized")) return true;
    if (contract == I("Number")) return t->k == K_INT || t->k == K_FLOAT;
    if (contract == I("Integer")) return t->k == K_INT;
    return false;
}

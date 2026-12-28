// The ledger: which variables are alive, who refers to whom, and what happens where paths meet.
//
// Every rule about lifetimes is enforced here. lower.c asks before it reads, writes, moves or
// borrows; nothing here depends on how code is generated.
#include "lower.h"

Fn *F;

Var *new_var(const char *name, Pos p, Type *t) {
    Var *v = mem(sizeof *v);
    v->name = name;
    v->p = p;
    v->t = t;
    v->slot = v->ptr = -1;
    v->scope = F->scope;
    v->order = ++F->order;
    v->s.life = ALIVE;
    push(&F->live, v);
    return v;
}
Var *new_temp(Type *t, Pos p) {
    Var *v = new_var("this value", p, t);
    v->temp = true;
    return v;
}
Var *lookup(const char *name) {
    int hide = 1 << 30, inner = 1 << 30;
    for (Scope *s = F->scope; s; s = s->up) if (s->k == SC_GUARD) { hide = s->hide_after; inner = s->depth; break; }
    for (int i = F->live.n - 1; i >= 0; --i) {
        Var *v = F->live.at[i];
        if (v->name == name && !v->temp && !v->guard && !(v->order > hide && v->scope->depth < inner)) return v;
    }
    return 0;
}
static int distance(const char *a, const char *b) {      // edits between two names; a swap of neighbours counts as one
    int n = strlen(a), m = strlen(b), d[33][33];
    if (n > 32 || m > 32) return 99;
    for (int i = 0; i <= n; ++i) for (int j = 0; j <= m; ++j) {
        if (!i || !j) { d[i][j] = i + j; continue; }
        int best = d[i - 1][j - 1] + (a[i - 1] != b[j - 1]);
        if (d[i - 1][j] + 1 < best) best = d[i - 1][j] + 1;
        if (d[i][j - 1] + 1 < best) best = d[i][j - 1] + 1;
        if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && d[i - 2][j - 2] + 1 < best) best = d[i - 2][j - 2] + 1;
        d[i][j] = best;
    }
    return d[n][m];
}
const char *nearest(const char *name, bool function, Pos p) {
    int n = strlen(name), limit = n > 4 ? 2 : n > 2 ? 1 : 0, best = limit + 1;
    const char *found = 0;
    if (function) {
        for (int i = 0; i < all_items.n; ++i) {
            Node *d = all_items.at[i];
            if (d->k != D_FN || !d->s || d->p.file != p.file) continue;
            int far = distance(name, d->s);
            if (far && far < best) best = far, found = d->s;
        }
        return found;
    }
    for (int i = F->live.n - 1; i >= 0; --i) {
        Var *v = F->live.at[i];
        if (v->temp || v->guard || !v->name) continue;
        int far = distance(name, v->name);
        if (far && far < best) best = far, found = v->name;
    }
    return found;
}
Scope *push_scope(ScopeKind k, Pos p) {
    Scope *s = mem(sizeof *s);
    s->up = F->scope;
    s->depth = F->scope ? F->scope->depth + 1 : 1;
    s->k = k;
    s->p = p;
    return F->scope = s;
}
Scope *lexical(void) {
    Scope *s = F->scope;
    while (s->k == SC_TEMP || s->k == SC_HOLD) s = s->up;
    return s;
}

// ---- the record of lifetimes, for tools ---------------------------------------------------
// One line per named variable: name, type, start, end, how it ended, and what it refers to.
// Positions are byte offsets. Generic functions and loops are checked more than once, so a
// variable can appear twice; readers keep the first.
Buf lifetimes;
File *main_file;
static void record(Var *v, Scope *s) {
    if (F->inst && F->inst->fast) return;       // the checked version is already recorded
    if (v->temp || v->guard || v->origin || v->result || !v->t || v->p.file != main_file || !v->name || v->name[0] < 'A') return;
    bool gone = v->s.life == MOVED || v->s.life == CONSUMED;
    int at = gone ? v->s.where.at + v->s.where.len : s->end ? s->end : s->p.at + s->p.len;
    if (gone && v->s.where.file != main_file) return;
    put(&lifetimes, "%s\t%s\t%d\t%d\t%d\t%s\t", v->name, v->t->name, v->p.at, v->p.len, at, v->s.life == MOVED ? "moved" : v->s.life == CONSUMED ? "consumed" : "scope");
    for (int i = 0; i < v->s.loans.n; ++i) if (!v->s.loans.at[i].root->temp) put(&lifetimes, "%s%s ", v->s.loans.at[i].kind == LOAN_SHARED ? "" : "mut ", v->s.loans.at[i].root->name);
    put(&lifetimes, "\n");
}

// ---- loans ------------------------------------------------------------------------------
static bool same_loan(const Loan *a, const Loan *b) {
    if (a->root != b->root || a->kind != b->kind || a->freeze != b->freeze || a->npath != b->npath) return false;
    for (int i = 0; i < a->npath; ++i) if (a->path[i] != b->path[i]) return false;
    return true;
}
void add_loan(Loans *l, Loan x) {
    for (int i = 0; i < l->n; ++i) if (same_loan(&l->at[i], &x)) return;
    Loans copy = {0};                   // snapshots share the old list
    for (int i = 0; i < l->n; ++i) push(&copy, l->at[i]);
    push(&copy, x);
    *l = copy;
}
Loans join_loans(Loans a, Loans b) {
    for (int i = 0; i < b.n; ++i) add_loan(&a, b.at[i]);
    return a;
}
static bool overlap(const Loan *l, const char **path, int n) {
    for (int i = 0; i < l->npath && i < n; ++i) if (l->path[i] != path[i]) return false;
    return true;
}
bool has_loans(Var *v) {
    for (int i = 0; i < F->live.n; ++i) {
        Var *w = F->live.at[i];
        if (w == v || w->s.life != ALIVE) continue;
        for (int j = 0; j < w->s.loans.n; ++j) if (w->s.loans.at[j].root == v) return true;
    }
    return false;
}

static const char *owner(Var *v) { return v->temp ? "this value" : fmt("'%s'", v->name); }

// A variable that refers to something already gone may not be used. Ordinary references keep
// their target alive, so this only happens through aliases.
static void check_targets(Var *v, Pos p, int depth) {
    if (depth > 8) return;
    for (int i = 0; i < v->s.loans.n; ++i) {
        Var *r = v->s.loans.at[i].root;
        if (r == v || r->origin) continue;
        if (r->s.life == MOVED || r->s.life == CONSUMED) {
            explain(r->s.where, "%s ended here", owner(r));
            fail("E080", p, "%s still refers to %s, which is gone", owner(v), owner(r));
        }
        if (v->s.loans.at[i].kind == LOAN_ALIAS) check_targets(r, p, depth + 1);
    }
}
void check_live(Var *v, Pos p) {
    if (v->s.life == MOVED) { explain(v->s.where, "%s was moved here", owner(v)); fail("E091", p, "%s has been moved, so it can no longer be used", owner(v)); }
    if (v->s.life == CONSUMED) { explain(v->s.where, v->once ? "it was read here, and '$' lets it be read once" : "it ended here"); fail("E052", p, "%s has been consumed", owner(v)); }
    if (v->s.life == PARTLY || v->s.life == UNSET) fail("E101", p, "%s does not have a value on every path", owner(v));
    if (v->s.frozen) { explain(v->s.where, "it was frozen here"); fail("E072", p, "%s is under an absolute freeze (~!)", owner(v)); }
    check_targets(v, p, 0);
}
void check_use(Var *v, const char **path, int npath, int use, Pos p) {
    check_live(v, p);
    if ((use == USE_SHARE || use == USE_MUT || use == USE_ALIAS) && v->s.isolated && !v->temp) fail("E071", p, "%s is isolated with '~', so nothing may refer to it", owner(v));
    for (int i = 0; i < F->live.n; ++i) {
        Var *w = F->live.at[i];
        if (w == v || w->s.life != ALIVE) continue;
        for (int j = 0; j < w->s.loans.n; ++j) {
            Loan *l = &w->s.loans.at[j];
            if (l->root != v || !overlap(l, path, npath)) continue;
            if (l->kind == LOAN_ALIAS) {        // an alias freezes nothing, but plain references may not mix with it
                if ((use == USE_SHARE || use == USE_MUT) && w->temp) { explain(w->p, "the alias is made here"); fail("E046", p, "%s is used here both through an alias and through a reference", owner(v)); }
                continue;
            }
            bool blocked = l->kind == LOAN_MUT || use == USE_WRITE || use == USE_MUT || use == USE_MOVE || use == USE_ALIAS;
            if (!blocked) continue;
            explain(w->p, w->temp ? "the reference is made here" : "%s refers to it, and lives until its scope ends or '$%s;'", owner(w), w->name);
            const char *how = l->kind == LOAN_MUT ? "mutably borrowed" : "borrowed";
            switch (use) {
            case USE_READ: fail("E047", p, "%s cannot be read while it is %s", owner(v), how);
            case USE_WRITE: fail("E047", p, "%s cannot be changed while it is %s", owner(v), how);
            case USE_MOVE: fail("E090", p, "%s cannot be moved while something refers to it", owner(v));
            default: fail("E046", p, "%s is already %s", owner(v), how);
            }
        }
    }
}

// The central rule: a reference may only be kept somewhere that ends no later than its target.
void check_reach(Loans l, Var *dest, Type *t, Pos p) {
    for (int i = 0; i < l.n; ++i) {
        Loan *x = &l.at[i];
        Var *r = x->root;
        if (x->freeze || r == dest) continue;
        if (dest->returned) {       // leaving the function
            if (r->origin && (r->index < 0 || (F->inst->from >> r->index & 1))) continue;
            if (r->origin) fail("E040", p, "this refers to parameter '%s', which is not named after 'from' in the signature", r->name);
            explain(r->p, "%s lives here, inside the function", owner(r));
            fail("E040", p, "this refers to %s, which ends when the function does", owner(r));
        }
        if (dest->origin) {
            if (r == dest) continue;
            explain(r->p, "it lives here");
            fail("E040", p, "a reference to %s cannot be stored through '%s', which may outlive it", owner(r), dest->name);
        }
        if (r->origin) continue;
        if (r->scope->depth > dest->scope->depth) {
            if (r->temp) fail("E040", p, "this value ends with the statement, so nothing can keep referring to it. Give it a name first");
            explain(r->p, "%s lives here", owner(r));
            fail("E040", p, "this refers to %s, which ends at its closing brace, before the reference would", owner(r));
        }
        if (r->scope == dest->scope && r->order > dest->order && has_hook(t)) {
            explain(r->p, "%s is declared here, so it ends first", owner(r));
            fail("E040", p, "%s has a destructor that could still use %s after it ends. Declare %s first", owner(dest), owner(r), owner(r));
        }
    }
}

void end_life(Var *v, int how, Pos p) {
    v->s.life = (u8)how;
    v->s.where = p;
    v->s.loans = (Loans){0};
}
void finish_once(void) {
    for (int i = 0; i < F->live.n; ++i) {
        Var *v = F->live.at[i];
        if (!v->once || !v->s.used || v->s.life != ALIVE || has_loans(v)) continue;
        drop_var(v);
        end_life(v, CONSUMED, v->s.where);
    }
}

// ---- leaving scopes ---------------------------------------------------------------------
static bool within(Var *v, Scope *s) { return v->scope && v->scope->depth >= s->depth; }

// Ends everything owned by scopes from the current one out to `s`, newest first. The states
// are left alone, because another path may still be using them.
static void unwind(Scope *s, Pos p) {
    int n = F->live.n;
    for (int i = n - 1; i >= 0; --i) {
        Var *v = F->live.at[i];
        if (!within(v, s) || v->s.life != ALIVE) continue;
        if (v->guard) { run_guard(v); F->live.n = n; continue; }
        if (v->linear) { explain(p, "its scope ends here"); fail("E510", v->p, "'%s' must be passed on or consumed with '$%s;'", v->name, v->name); }
        drop_var(v);
    }
}
static void forget(Scope *s) {
    int n = 0;
    for (int i = 0; i < F->live.n; ++i) if (!within(F->live.at[i], s)) F->live.at[n++] = F->live.at[i];
    F->live.n = n;
}
void end_scope(void) {
    Scope *s = F->scope;
    for (int i = 0; i < F->live.n; ++i) if (F->live.at[i]->scope == s) record(F->live.at[i], s);
    if (!F->dead) unwind(s, s->p);
    forget(s);
    F->scope = s->up;
    if (!F->dead) finish_once();
}

Snapshot take_snapshot(void) {
    Snapshot s = {0};
    for (int i = 0; i < F->live.n; ++i) push(&s, ((Kept){F->live.at[i], F->live.at[i]->s}));
    return s;
}
void restore(const Snapshot *s) {
    F->live.n = 0;
    for (int i = 0; i < s->n; ++i) {
        push(&F->live, s->at[i].v);
        s->at[i].v->s = s->at[i].s;
    }
}
Join *new_join(void) {
    Join *j = mem(sizeof *j);
    j->label = new_label();
    return j;
}
void add_edge(Join *j, Pos p) {
    Edge e = {mem(sizeof(Code)), take_snapshot(), p};
    emit(O_SUB)->code = e.code;
    push(&j->edges, e);
}
void leave(Scope *target, Join *to, Pos p) {
    unwind(target, p);
    Vars all = {0};
    for (int i = 0; i < F->live.n; ++i) push(&all, F->live.at[i]);
    forget(target);
    add_edge(to, p);
    F->live = all;
    emit(O_BR)->a = to->label;
    F->dead = true;
    F->dead_at = p;
}

// Combines the states of the paths that arrive here. A value that some paths moved and others
// kept ends on the paths that kept it, so no flag is needed while the program runs.
void meet(Join *j) {
    if (!j->edges.n) { F->dead = true; return; }
    F->dead = false;
    Edge *first = &j->edges.at[0];
    for (int e = 1; e < j->edges.n; ++e) {
        Snapshot *a = &first->snap, *b = &j->edges.at[e].snap;
        Snapshot *more = a->n > b->n ? a : b, *less = a->n > b->n ? b : a;
        for (int i = 0; i < more->n; ++i) {
            bool found = false;
            for (int k = 0; k < less->n; ++k) found |= less->at[k].v == more->at[i].v;
            if (!found && !more->at[i].v->temp) fail("E021", more->at[i].v->p, "'%s' is passed out on only some paths, so it might not exist afterwards", more->at[i].v->name);
        }
    }
    Code *out = F->out;
    Snapshot result = {0};
    for (int i = 0; i < first->snap.n; ++i) {
        Kept k = first->snap.at[i];
        bool gone = false, alive = false, unset = false;
        Pos where = {0};
        int how = MOVED;
        for (int e = 0; e < j->edges.n; ++e) {
            State *s = 0;
            for (int m = 0; m < j->edges.at[e].snap.n; ++m) if (j->edges.at[e].snap.at[m].v == k.v) s = &j->edges.at[e].snap.at[m].s;
            if (!s) continue;
            if (s->life == MOVED || s->life == CONSUMED) { gone = true; where = s->where; how = s->life; }
            else if (s->life == ALIVE) alive = true;
            else unset = true;
            k.s.loans = join_loans(k.s.loans, s->loans);
            k.s.full &= s->full;
            k.s.mut &= s->mut;
            k.s.frozen |= s->frozen;
            k.s.isolated |= s->isolated;
            k.s.used |= s->used;
        }
        if (gone && alive) {
            for (int e = 0; e < j->edges.n; ++e) {
                Snapshot *s = &j->edges.at[e].snap;
                for (int m = 0; m < s->n; ++m) {
                    if (s->at[m].v != k.v || s->at[m].s.life != ALIVE) continue;
                    F->out = j->edges.at[e].code;
                    k.v->s = s->at[m].s;
                    drop_var(k.v);
                }
            }
        }
        if (gone) { k.s.life = (u8)how; k.s.where = where; k.s.loans = (Loans){0}; }
        else if (unset) k.s.life = alive ? PARTLY : k.s.life == PARTLY ? PARTLY : UNSET;
        push(&result, k);
    }
    F->out = out;
    restore(&result);
}

// After one round of a loop: does the next round start with less certainty than was assumed?
bool grew(Snapshot *into, const Snapshot *back, Pos p) {
    bool changed = false;
    for (int i = 0; i < into->n; ++i) {
        State *a = &into->at[i].s;
        const State *b = 0;
        for (int k = 0; k < back->n; ++k) if (back->at[k].v == into->at[i].v) b = &back->at[k].s;
        if (!b) continue;
        Var *v = into->at[i].v;
        if (a->life == ALIVE && (b->life == MOVED || b->life == CONSUMED)) {
            explain(p, "the loop starts here");
            fail(b->life == MOVED ? "E091" : "E052", b->where, "%s ends in the first round of this loop, so the next round could not use it", owner(v));
        }
        if ((a->life == MOVED || a->life == CONSUMED) && b->life == ALIVE) {
            explain(a->where, "it ended here, before the loop");
            fail("E091", p, "%s is given a new value in this loop and still has it when the next round starts, but had none in the first. Give it a value before the loop", owner(v));
        }
        if (a->life == UNSET && b->life != UNSET) { a->life = PARTLY; changed = true; }
        int n = a->loans.n;
        a->loans = join_loans(a->loans, b->loans);
        changed |= a->loans.n != n;
        if (a->full && !b->full) { a->full = false; changed = true; }
        if (!a->frozen && b->frozen) { a->frozen = true; a->where = b->where; changed = true; }
    }
    return changed;
}

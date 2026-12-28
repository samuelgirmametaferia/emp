// Shared by ledger.c (lifetimes) and lower.c (types and code).
#ifndef LOWER_H
#define LOWER_H
#include "emp.h"

typedef struct Var Var;
typedef struct Scope Scope;

// A loan says that a value refers to storage owned by `root`.
enum { LOAN_SHARED, LOAN_MUT, LOAN_ALIAS };
typedef struct {
    Var *root;
    const char *path[4]; int npath;     // which part of it; fields are tracked separately
    u8 kind;
    bool freeze;                        // blocks `root` but is not where the data lives (a re-borrow)
} Loan;
typedef VEC(Loan) Loans;

// What the ledger knows about a variable at one point of the program.
enum { UNSET, ALIVE, MOVED, CONSUMED, PARTLY };
typedef struct {
    u8 life; Pos where;                 // where it was moved or consumed
    bool mut, konst, isolated, frozen, full, used;      // full: a voidable known to hold a value
    Loans loans;
} State;
struct Var {
    const char *name; Pos p; Type *t;
    int slot, ptr;                      // storage: a stack slot, or a register holding its address
    Scope *scope; int order;
    bool temp, param, once, linear, origin, captured, result, returned;
    Node *guard;                        // not a variable but a `$ { }` waiting for the scope to end
    int index;                          // which parameter an origin stands for
    State s;
};
typedef VEC(Var *) Vars;
typedef struct { Var *v; State s; } Kept;
typedef VEC(Kept) Snapshot;

// Where several paths meet. Each edge has room for code that only runs on that path.
typedef struct { Code *code; Snapshot snap; Pos p; } Edge;
typedef struct { int label; VEC(Edge) edges; } Join;

typedef enum { SC_FN, SC_BLOCK, SC_IF, SC_MATCH, SC_LOOP, SC_TEMP, SC_GUARD, SC_HOLD } ScopeKind;
struct Scope {
    Scope *up; ScopeKind k; int depth;
    const char *label;
    bool takes;                         // a plain `!` stops here
    Var *res;                           // receives passed values; its type may still be unknown
    Type *expect;
    Join *out, *next;                   // `!!` goes to out; in a loop `!` goes to next
    Code *pre;                          // code before a loop, for its result list
    int hide_after;                     // a guard does not see variables declared after it
    Pos p; int end;                     // end: offset just after the closing brace, if there is one
};

typedef struct { Node *fn; Env *env; Type *t; Func *f; Type **params; int nparams; Type *ret; unsigned from; bool done, busy, fast; } Inst;

typedef struct Fn {
    struct Fn *up;
    Func *f; Inst *inst; Code *out; Scope *scope; Env *env;
    Vars live;
    int order, labels;
    bool dead; Pos dead_at;
    int unsafe;
    bool trusted;                       // standard library code may call the runtime
} Fn;
extern Fn *F;

// ledger.c
Var *new_var(const char *name, Pos p, Type *t);
Var *new_temp(Type *t, Pos p);
Var *lookup(const char *name);
const char *nearest(const char *name, bool function, Pos p);   // a similar name for an error, or 0
Scope *push_scope(ScopeKind k, Pos p);
Scope *lexical(void);
void end_scope(void);                   // ends the current scope, dropping what it owns
void leave(Scope *target, Join *to, Pos p);     // jumps out of every scope up to and including target
Join *new_join(void);
void add_edge(Join *j, Pos p);
void meet(Join *j);
Snapshot take_snapshot(void);
void restore(const Snapshot *s);
bool grew(Snapshot *into, const Snapshot *back, Pos p);
Loans join_loans(Loans a, Loans b);
void add_loan(Loans *l, Loan x);
void check_live(Var *v, Pos p);
enum { USE_READ, USE_WRITE, USE_SHARE, USE_MUT, USE_ALIAS, USE_MOVE };
void check_use(Var *v, const char **path, int npath, int use, Pos p);
void check_reach(Loans l, Var *dest, Type *t, Pos p);
void end_life(Var *v, int how, Pos p);
void finish_once(void);
bool has_loans(Var *v);

// lower.c
void drop_var(Var *v);
void run_guard(Var *v);

// ir.c helpers
int reg(int type);
Ins *emit(Op op);
int emit_int(int type, i64 n);
int emit_bin(Bin op, int type, bool sign, int a, int b);
int emit_cmp(Bin op, int a, int b);
int new_slot(int size, int align, int type);
int slot_addr(int slot);
int emit_load(Mem m, bool sign, int ptr, i64 off);
void emit_store(Mem m, int ptr, i64 off, int v);
int emit_offset(int ptr, i64 off);
void emit_copy(int dst, int src, i64 n);
void emit_zero(int dst, i64 n);
int emit_call(const char *name, int ret, int nargs, const int *args);
void op_label(Op op, int label);
int new_label(void);
#endif

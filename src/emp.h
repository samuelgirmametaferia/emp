// EMP compiler: shared definitions.
//
//   source -> lex.c -> parse.c -> lower.c (types, ledger, code) -> ir -> llvm.c or wasm.c
//
// A function is checked and lowered in one pass over its syntax tree. Generic functions are
// lowered once per set of type arguments.
#ifndef EMP_H
#define EMP_H
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t i64;

// ---- base.c: memory lives until the compiler exits -------------------------------------
void *mem(size_t n);                            // zeroed
char *fmt(const char *f, ...);
char *intern(const char *s, size_t n);          // equal text gives equal pointers
#define I(s) intern(s, sizeof(s) - 1)

#define VEC(T) struct { T *at; int n, cap; }
void vec_grow(void *vec, size_t item);
#define push(v, x) ((v)->n == (v)->cap ? vec_grow((v), sizeof *(v)->at) : (void)0, (v)->at[(v)->n++] = (x))
#define last(v) ((v)->at[(v)->n - 1])

typedef struct { const char *name, *text; } File;
typedef struct { File *file; int at, len; } Pos;

// Reports an error and leaves the current function (or the compiler). `why` may be null.
_Noreturn void fail(const char *code, Pos p, const char *f, ...);
void explain(Pos p, const char *f, ...);        // attaches a second location to the next error
void warn(const char *code, Pos p, const char *f, ...);

typedef struct { char *at; size_t n, cap; } Buf;
void put(Buf *b, const char *f, ...);
void put_bytes(Buf *b, const void *p, size_t n);

// Supplied by main.c (native) or by the page (browser).
void host_report(const char *text, size_t n);
_Noreturn void host_abandon(void);

// ---- lex.c ------------------------------------------------------------------------------
typedef enum { T_END, T_NAME, T_INT, T_FLOAT, T_STR, T_FSTR, T_CHAR, T_OP } TokKind;
typedef struct { TokKind k; Pos p; const char *s; int len; u64 n; double f; bool space; } Tok;  // s: interned name or operator, or text
typedef VEC(Tok) Toks;
Toks lex(File *f, int from, int to);

// ---- parse.c ----------------------------------------------------------------------------
typedef struct Node Node;
typedef VEC(Node *) Nodes;
typedef enum {
    // types
    TY_NAME, TY_REF, TY_SLICE, TY_LIST, TY_ARRAY, TY_TUPLE, TY_OPT, TY_PTR, TY_FN, TY_ASSOC, TY_VOID,
    // expressions
    E_INT, E_FLOAT, E_STR, E_FSTR, E_CHAR, E_BOOL, E_NEN, E_VOID, E_NAME, E_PATH, E_FIELD, E_INDEX, E_CALL,
    E_UNARY, E_BINARY, E_REF, E_DEREF, E_MOVE, E_CAST, E_RANGE, E_LIST, E_FILL, E_TUPLE, E_STRUCT, E_BLOCK, E_IF,
    E_MATCH, E_WHILE, E_FOR, E_LOOP, E_CLOSURE, E_TRY, E_SWALLOW, E_PRINT, E_ZERO,
    // statements
    S_LET, S_ASSIGN, S_EXPR, S_PASS, S_CONSUME, S_MUT, S_CONST, S_LOCK, S_GUARD,
    // patterns
    P_ANY, P_BIND, P_VALUE, P_RANGE, P_OR, P_VARIANT, P_TUPLE,
    // items
    D_FN, D_STRUCT, D_ENUM, D_BIND, D_CONTRACT, D_CONST, D_TYPE, D_PARAM, D_FIELD, D_VARIANT, D_ARM, D_CAPTURE,
} Kind;

enum { // Node.flag
    F_MUT = 1, F_CONST = 2, F_ONCE = 4, F_ISOLATED = 8, F_FROZEN = 16, F_PASS = 32, F_GLOBAL = 64, F_LINEAR = 128,
    F_ALIAS = 256, F_MOVE = 512, F_REF = 1024, F_FIXED = 2048, F_PUB = 4096, F_EXTERN = 8192, F_TEST = 16384,
    F_BAIL = 32768, F_INCLUSIVE = 65536, F_STRICT = 1 << 17, F_ARROW = 1 << 18, F_UNSAFE = 1 << 19, F_NAMED = 1 << 20, F_CHAOS = 1 << 21,
};

struct Node {
    Kind k; Pos p; int flag;
    const char *s;              // name, operator or text
    int len;                    // of text
    u64 n; double f;
    Node *type;                 // declared type
    Node *a, *b, *c, *d;        // meaning depends on k, see parse.c
    Nodes list, params, args;
    int id;
};
typedef struct { Nodes items; } Unit;
void parse_file(File *f, Nodes *items);
bool read_module(const char *from, const char *name, File *out);    // main.c

// ---- type.c -----------------------------------------------------------------------------
typedef struct Type Type;
typedef enum {
    K_VOID, K_NEVER, K_NEN, K_BOOL, K_CHAR, K_INT, K_FLOAT, K_REF, K_SLICE, K_LIST, K_ARRAY, K_TUPLE, K_OPT, K_HEAP,
    K_STRUCT, K_ENUM, K_PTR, K_FN, K_CLOSURE,
} TypeKind;
typedef struct Env { const char *name; Type *t; i64 n; bool is_n; struct Env *up; } Env;
typedef struct { const char *name; Type *t; int off; Node *decl; } Field;
typedef struct { const char *name; Field *fields; int n; Node *decl; } Variant;
struct Type {
    TypeKind k; const char *name;
    int bits; bool sign, mut, alias, strict;    // int, float, reference
    Type *el; i64 n;                            // element, and length of a fixed array
    Type **args; int nargs; Type *ret;
    Node *decl; Env *env;
    bool laid, laying; int size, align;
    Field *fields; int nfields;                 // struct, tuple, closure
    Variant *variants; int nvariants;           // enum
    signed char owns, holds_ref, hooks;         // -1 no, 1 yes, 0 not known yet
};
extern Type *t_void, *t_never, *t_nen, *t_bool, *t_char, *t_i32, *t_i64, *t_u64, *t_f64, *t_str, *t_text;
void types_init(void);
Type *type_int(int bits, bool sign);
Type *type_ref(Type *el, bool mut, bool alias);
Type *type_slice(Type *el, bool mut);
Type *type_list(Type *el);
Type *type_array(Type *el, i64 n);
Type *type_opt(Type *el);
Type *type_heap(Type *el);
Type *type_tuple(Type **a, int n);
Type *type_named(Node *decl, Type **args, int n, const i64 *ns);
Type *type_closure(Node *n, Field *caps, int ncaps, Type **params, int nparams, Type *ret);
Type *resolve(Node *ty, Env *env);
void layout(Type *t);
bool scalar(Type *t);                           // fits in one register
bool owns(Type *t);                             // needs work when it dies
bool holds_ref(Type *t);
bool holds_alias(Type *t);
bool plain(Type *t);                            // copying it is copying its bytes
bool has_hook(Type *t);                         // a user-written destructor runs inside it
bool unify(Node *ty, Type *t, Env **env, Nodes *generics);
Env *bind_env(Env *up, const char *name, Type *t);
Env *env_find(Env *e, const char *name);
i64 const_int(Node *e, Env *env);
Node *find_item(const char *name, Pos from);
Node *find_const(const char *name, Pos from);

typedef struct { Node *fn, *bind; Env *env; } Method;
bool find_method(Type *t, const char *name, Method *out);
Node *find_hook(Type *t, Env **env);
bool bound_to(Type *t, const char *contract, Env **env);
extern Nodes all_items;
void add_items(Nodes *items);

// ---- ir.c -------------------------------------------------------------------------------
// Registers hold one i32, i64, f32, f64 or pointer and are written once. Control flow is
// nested (block, loop, if), which suits both LLVM and WebAssembly.
typedef enum { R_NONE, R_I32, R_I64, R_F32, R_F64, R_PTR } Reg;
typedef enum { M_8, M_16, M_32, M_64, M_F32, M_F64, M_PTR } Mem;
typedef enum {
    O_INT, O_FLOAT, O_SLOT, O_DATA, O_FNPTR, O_LOAD, O_STORE, O_GET, O_SET, O_BIN, O_CMP, O_CONV, O_CALL, O_CALLPTR,
    O_COPY, O_ZERO, O_BLOCK, O_LOOP, O_IF, O_ELSE, O_END, O_BR, O_BRIF, O_RET, O_TRAP, O_SUB,
} Op;
typedef enum { B_ADD, B_SUB, B_MUL, B_SDIV, B_UDIV, B_SREM, B_UREM, B_AND, B_OR, B_XOR, B_SHL, B_SSHR, B_USHR, B_EQ, B_NE, B_SLT, B_SLE, B_SGT, B_SGE, B_ULT, B_ULE, B_UGT, B_UGE } Bin;
typedef enum { C_ZEXT, C_SEXT, C_TRUNC, C_S2F, C_U2F, C_F2S, C_F2U, C_FEXT, C_FTRUNC, C_NEG, C_SQRT, C_FLOOR, C_PTR2INT, C_INT2PTR } Conv;
typedef struct Ins Ins;
typedef VEC(Ins) Code;
struct Ins { u8 op, reg, mem, sub; bool sign; int d, a, b, c; i64 n; double f; const char *name; int *args; int nargs; Code *code; };
typedef struct { int size, align; bool addressed; u8 reg; bool sign; } Slot;
typedef struct { const char *name; u8 *params; int nparams; u8 ret; bool external, exported, relaxed, talks; Code *code; VEC(u8) regs; VEC(Slot) slots; } Func;
typedef struct { VEC(Func *) funcs; VEC(Buf) data; } Module;
extern Module module;
int add_data(const void *p, size_t n);
Func *add_func(const char *name);
extern bool chaos;                               // build the unchecked versions of chaos functions
extern const char *llvm_attr;                   // extra attributes, for sanitizer builds
void emit_llvm(Buf *out);
void emit_wasm(Buf *out);

// ---- lower.c ----------------------------------------------------------------------------
void compile(File *main, bool tests);
extern Buf lifetimes;                   // see record() in ledger.c
extern File *main_file;
extern const char std_source[];
#endif

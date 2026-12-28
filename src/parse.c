#include "emp.h"

static Toks toks;
static int at;
static bool no_struct;          // inside `if x {`, a brace starts the block, not a struct value
static bool fixed;              // reading a hole inside text: every position is the text's
static Pos fixed_pos;

static Tok *tk(void) { return &toks.at[at]; }
static Tok *peek(int n) { return &toks.at[at + n < toks.n ? at + n : toks.n - 1]; }
static bool op_at(int n, const char *s) { return peek(n)->k == T_OP && !strcmp(peek(n)->s, s); }
static bool is(const char *s) { return op_at(0, s); }
static bool word_at(int n, const char *s) { return peek(n)->k == T_NAME && !strcmp(peek(n)->s, s); }
static bool word(const char *s) { return word_at(0, s); }
static bool eat(const char *s) { return is(s) ? ++at, true : false; }
static bool eat_word(const char *s) { return word(s) ? ++at, true : false; }
static Pos here(void) { return fixed ? fixed_pos : tk()->p; }
static const char *found(void) {
    Tok *t = tk();
    return t->k == T_END ? "the end of the file" : fmt("'%.*s'", t->p.len > 24 ? 24 : t->p.len, t->p.file->text + t->p.at);
}
// Syntax from other languages, reported with the way EMP writes it.
static void habit(void) {
    Tok *before = at ? &toks.at[at - 1] : 0, *earlier = at > 1 ? &toks.at[at - 2] : 0;
    if (word("and") || word("or")) fail("E014", here(), "EMP has no '%s'. Write '%s'", tk()->s, word("and") ? "&&" : "||");
    if (before && before->k == T_NAME && !strcmp(before->s, "not") && !fixed) fail("E014", before->p, "EMP has no 'not'. Write '!(a == b)' or 'a != b'");
    if (is("?") || (before && before->k == T_OP && !strcmp(before->s, "?") && (tk()->k == T_INT || tk()->k == T_FLOAT || tk()->k == T_STR || tk()->k == T_CHAR || tk()->k == T_NAME))) fail("E014", here(), "EMP has no '? :'. Write 'if (a) { !b; } else { !c; }'");
    if (is("++")) fail("E014", here(), "EMP has no '++'. Write '+= 1'");
    if (before && earlier && before->k == T_OP) {
        if (is("+") && !strcmp(before->s, "+")) fail("E014", before->p, "EMP has no '++'. Write '+= 1'");
        if (is(";") && !strcmp(before->s, "-") && earlier->k == T_OP && !strcmp(earlier->s, "-")) fail("E014", earlier->p, "EMP has no '--'. Write '-= 1'");
    }
}
static void need(const char *s, const char *where) {
    if (!is(s)) habit();
    if (!eat(s)) fail("E010", here(), "expected '%s' %s, but found %s", s, where, found());
}
static const char *name(const char *what) {
    if (tk()->k != T_NAME) fail("E010", here(), "expected %s, but found %s", what, found());
    return toks.at[at++].s;
}
static Node *node(Kind k, Pos p) {
    static int ids;
    Node *n = mem(sizeof *n);
    n->k = k;
    n->p = p;
    n->id = ++ids;
    return n;
}
static Node *with(Kind k, Pos p, Node *a, Node *b) { Node *n = node(k, p); n->a = a; n->b = b; return n; }
static Pos upto(Pos p) {        // stretches a position to the last token read
    if (fixed || !at) return p;
    Pos e = toks.at[at - 1].p;
    if (e.file == p.file && e.at + e.len > p.at) p.len = e.at + e.len - p.at;
    return p;
}

static Node *expr(void), *block(void), *type(void), *pattern(void), *unary(void), *statement(void);

// ---- types ------------------------------------------------------------------------------
static void close_angle(void) {
    if (is(">>")) { tk()->s = I(">"); return; }     // `List<List<i32>>`
    need(">", "to close the type arguments");
}
static void type_args(Nodes *out) {
    do {
        if (is(">")) break;
        if (tk()->k == T_INT || is("{")) push(out, tk()->k == T_INT ? unary() : block());
        else push(out, type());
    } while (eat(","));
    close_angle();
}
static Node *type(void) {
    Pos p = here();
    Node *n;
    if (eat("?")) {
        if (tk()->k != T_NAME && !is("&") && !is("[") && !is("(") && !is("*") && !is("~")) fail("E010", p, "a voidable type names what it may hold, like ?i32");
        n = with(TY_OPT, p, type(), 0);
    } else if (eat("&")) {
        int f = eat_word("mut") ? F_MUT : 0;
        if (eat("@")) f |= F_ALIAS;
        if (is("[") && !op_at(1, "]") && !op_at(1, "~")) {      // &[T] is a view
            ++at;
            n = with(TY_SLICE, p, type(), 0);
            need("]", "after the element type");
            if (f & F_ALIAS) fail("E080", p, "an alias points at a variable, not at list elements");
        } else n = with(TY_REF, p, type(), 0);
        n->flag |= f;
    } else if (eat("*")) {
        n = node(TY_PTR, p);
        n->flag = eat_word("mut") ? F_MUT : 0;
        n->a = type();
    } else if (eat("~")) {
        n = type();
        if (n->k != TY_ARRAY) fail("E010", p, "a fixed type gives its length, like [~8; char]");
        n->flag |= F_FIXED;
    } else if (eat("[")) {
        bool fix = eat("~");
        if (!fix && eat("]")) n = with(TY_LIST, p, type(), 0);
        else if (fix || tk()->k == T_INT || (tk()->k == T_NAME && op_at(1, ";"))) {
            n = node(TY_ARRAY, p);
            n->flag = fix ? F_FIXED : 0;
            n->b = expr();
            need(";", "between the length and the element type");
            n->a = type();
            need("]", "after the element type");
        } else {
            n = with(TY_LIST, p, type(), 0);
            if (eat(";")) { n->k = TY_ARRAY; n->flag = F_FIXED; n->b = expr(); }
            need("]", "after the element type");
        }
    } else if (eat("(")) {
        n = node(TY_TUPLE, p);
        while (!is(")")) { push(&n->list, type()); if (!eat(",")) break; }
        need(")", "after the tuple's types");
        if (!n->list.n) n->k = TY_VOID;
    } else if (eat_word("_")) n = node(TY_VOID, p);
    else if (word("fn") && op_at(1, "(")) {
        at += 2;
        n = node(TY_FN, p);
        while (!is(")")) { push(&n->list, type()); if (!eat(",")) break; }
        need(")", "after the parameter types");
        if (eat(":")) n->a = type();
    } else {
        n = node(TY_NAME, p);
        n->s = name("a type");
        while (eat("::")) {
            if (eat("<")) { type_args(&n->list); continue; }
            Node *outer = n;
            n = node(TY_NAME, here());
            n->s = name("a type");
            if (outer->s == I("Self") || outer->s[1] == 0) { n->k = TY_ASSOC; n->a = outer; }
        }
        if (is("<")) { ++at; type_args(&n->list); }
    }
    n->p = upto(p);
    return n;
}

// ---- text with holes --------------------------------------------------------------------
static void text_part(Nodes *out, Buf *b, Pos p) {
    if (!b->n) return;
    Node *n = node(E_STR, p);
    n->s = b->at;
    n->len = (int)b->n;
    push(out, n);
    *b = (Buf){0};
}
static void holes(const char *s, int len, Pos p, Nodes *args, Nodes *out) {
    Buf b = {0};
    int used = 0, from = p.at;
    for (int i = 0; i < len; ++i) {
        if (s[i] == '\\' && i + 1 < len && (s[i + 1] == '{' || s[i + 1] == '}')) { put_bytes(&b, s + ++i, 1); continue; }
        if (s[i] != '{') { put_bytes(&b, s + i, 1); continue; }
        int start = ++i, depth = 1;
        for (; i < len; ++i) {
            if (s[i] == '{') ++depth;
            if (s[i] == '}' && !--depth) break;
        }
        if (i >= len) fail("E011", p, "a '{' in this text is never closed. Write \\{ for a plain brace");
        text_part(out, &b, p);
        if (i == start) {
            if (!args || used >= args->n) fail("E011", p, "this text has more {} than values");
            push(out, args->at[used++]);
            continue;
        }
        File *f = mem(sizeof *f);
        *f = (File){"text", fmt("%.*s", i - start, s + start)};
        Toks keep = toks;
        int keep_at = at;
        bool keep_fixed = fixed;
        Pos keep_pos = fixed_pos;
        toks = lex(f, 0, i - start);
        at = 0;
        fixed = true;
        fixed_pos = p;
        const char *spot = p.file && p.file->text ? strstr(p.file->text + from, fmt("{%s}", f->text)) : 0;
        if (spot) {                             // errors point at the value itself
            int base = (int)(spot - p.file->text) + 1;
            for (int t = 0; t < toks.n; ++t) toks.at[t].p = (Pos){p.file, base + toks.at[t].p.at, toks.at[t].p.len};
            from = base + (i - start);
            fixed = false;
        }
        push(out, expr());
        if (tk()->k != T_END) fail("E011", p, "'{%.*s}' is not a single value", i - start, s + start);
        toks = keep;
        at = keep_at;
        fixed = keep_fixed;
        fixed_pos = keep_pos;
    }
    text_part(out, &b, p);
    if (args && used < args->n) fail("E011", args->at[used]->p, "there is no {} in the text for this value");
}

// ---- expressions ------------------------------------------------------------------------
static void call_args(Nodes *out) {
    bool keep = no_struct;
    no_struct = false;
    while (!is(")")) { push(out, expr()); if (!eat(",")) break; }
    need(")", "after the arguments");
    no_struct = keep;
}
static bool says(const char *s) {
    static const char *const list[] = {"print", "println", "write", "panic", "format", "assert", "assert_eq", 0};
    for (int i = 0; list[i]; ++i) if (!strcmp(s, list[i])) return true;
    return false;
}
// print("{x}"), write, format, panic, assert, assert_eq; a `!` after the name is accepted.
static Node *say(const char *what, Pos p) {
    Node *n = node(E_PRINT, p);
    Nodes args = {0};
    n->s = what;
    call_args(&args);
    int first = !strcmp(what, "assert") ? 1 : !strcmp(what, "assert_eq") ? 2 : 0;
    if (args.n < first) fail("E011", upto(p), "%s takes %d value%s", what, first, first > 1 ? "s" : "");
    for (int i = 0; i < first; ++i) push(&n->args, args.at[i]);
    Nodes rest = {0};
    for (int i = first + 1; i < args.n; ++i) push(&rest, args.at[i]);
    if (args.n > first) {
        Node *t = args.at[first];
        if (t->k == E_STR) holes(t->s, t->len, t->p, &rest, &n->list);
        else if (rest.n) fail("E011", t->p, "text with {} comes before the values");
        else push(&n->list, t);
    }
    n->p = upto(p);
    return n;
}
static Node *closure(Pos p) {
    Node *n = node(E_CLOSURE, p);
    if (eat("|")) {
        need("[", "to list what the closure captures");
        while (!is("]")) {
            Node *c = node(D_CAPTURE, here());
            if (eat("&")) c->flag = eat_word("mut") ? F_REF | F_MUT : F_REF;
            else if (eat("#")) c->flag = F_MOVE;
            c->s = name("a variable to capture");
            c->p = upto(c->p);
            push(&n->args, c);
            if (!eat(",")) break;
        }
        need("]", "after the captures");
        need("|", "after the captures");
    } else at += 1;                     // `||`: captures nothing
    need("(", "to list the closure's parameters");
    while (!is(")")) {
        Node *a = node(D_PARAM, here());
        if (eat_word("mut")) a->flag = F_MUT;
        a->s = name("a parameter");
        need(":", "and the parameter's type");
        a->type = type();
        push(&n->params, a);
        if (!eat(",")) break;
    }
    need(")", "after the parameters");
    if (eat(":")) n->type = type();
    need("->", "before the closure's body");
    if (is("{")) n->b = block();
    else { n->a = expr(); n->flag = F_ARROW; }
    return n;
}
static Node *condition(void) {
    bool keep = no_struct;
    no_struct = true;
    Node *e = expr();
    no_struct = keep;
    return e;
}
static Node *if_expr(void) {
    Pos p = here();
    ++at;
    Node *n = node(E_IF, p);
    if (eat_word("let")) { n->d = pattern(); need("=", "after the pattern"); }
    n->a = condition();
    n->b = block();
    if (eat_word("else")) n->c = word("if") ? if_expr() : block();
    return n;
}
static Node *match_expr(void) {
    Pos p = here();
    ++at;
    Node *n = node(E_MATCH, p);
    n->a = condition();
    n->p = upto(p);
    need("{", "to list the match's patterns");
    while (!is("}")) {
        Node *arm = node(D_ARM, here());
        arm->a = pattern();
        if (eat_word("if")) arm->b = condition();
        need("->", "after the pattern");
        bool keep = no_struct;
        no_struct = false;
        arm->c = is("{") ? block() : expr();
        no_struct = keep;
        push(&n->list, arm);
        eat(",");
        eat(";");
    }
    ++at;
    return n;
}
static Node *loop_expr(void) {
    Pos p = here();
    Node *n;
    if (eat_word("loop")) { n = node(E_LOOP, p); n->b = block(); return n; }
    if (eat_word("while")) {
        n = node(E_WHILE, p);
        if (eat_word("let")) { n->d = pattern(); need("=", "after the pattern"); }
        n->a = condition();
        if (eat_word("defer")) { need("(", "after defer"); n->c = statement(); need(")", "after the defer expression"); }
        n->b = block();
        if (eat_word("else")) push(&n->args, block());
        return n;
    }
    ++at;
    if (is("(") && (word_at(1, "lt") || word_at(1, "let") || word_at(1, "int") || (peek(1)->k == T_NAME && op_at(2, "=")))) fail("E014", p, "EMP has no three-part 'for'. Write 'for i in 0..10 { ... }'");
    n = node(E_FOR, p);
    int i = at, depth = 0;              // `for pattern in values {` or `for range {`
    bool named = false;
    for (; toks.at[i].k != T_END; ++i) {
        Tok *t = &toks.at[i];
        if (t->k == T_NAME && !strcmp(t->s, "in") && !depth) { named = true; break; }
        if (t->k != T_OP) continue;
        if (strchr("([{", t->s[0]) && !t->s[1]) { if (t->s[0] == '{' && !depth && i > at && toks.at[i - 1].k != T_NAME) break; ++depth; }
        if (strchr(")]}", t->s[0]) && !t->s[1]) --depth;
        if (depth < 0 || (t->s[0] == ';' && !depth)) break;
    }
    if (named) { n->a = pattern(); if (!eat_word("in")) fail("E010", here(), "expected 'in', but found %s", found()); }
    n->b = condition();
    n->c = block();
    return n;
}
// In `[count; x]`, is x a type (fill with empty values) or a value to repeat?
static bool like_type(int k) {
    Tok *t = peek(k);
    if (t->k == T_OP) {
        if (t->s == I("?")) return true;
        if (t->s == I("&")) return like_type(k + 1) || (peek(k + 1)->k == T_NAME && !strcmp(peek(k + 1)->s, "mut"));
        if (t->s != I("[")) return false;
        if (op_at(k + 1, "]")) return true;
        for (int i = k + 1, depth = 0; peek(i)->k != T_END; ++i) {
            if (op_at(i, "[") || op_at(i, "(") || op_at(i, "{")) ++depth;
            if (op_at(i, ")") || op_at(i, "}")) --depth;
            if (op_at(i, "]") && depth-- == 0) return false;
            if (op_at(i, ";") && !depth) return like_type(i + 1);
        }
        return false;
    }
    if (t->k != T_NAME) return false;
    static const char *const prims[] = {"bool", "char", "string", "f32", "f64", "usize", "isize", 0};
    const char *s = t->s;
    for (int i = 0; prims[i]; ++i) if (!strcmp(s, prims[i])) return true;
    if ((s[0] == 'i' || s[0] == 'u') && s[1] >= '1' && s[1] <= '9') return true;
    return s[0] >= 'A' && s[0] <= 'Z' && !(s[1] >= 'A' && s[1] <= 'Z') && (op_at(k + 1, "]") || op_at(k + 1, "<"));
}
static Node *primary(void) {
    Pos p = here();
    Tok *t = tk();
    Node *n;
    switch (t->k) {
    case T_INT: ++at; n = node(E_INT, p); n->n = t->n; return n;
    case T_FLOAT: ++at; n = node(E_FLOAT, p); n->f = t->f; return n;
    case T_CHAR: ++at; n = node(E_CHAR, p); n->n = t->n; return n;
    case T_STR: ++at; n = node(E_STR, p); n->s = t->s; n->len = t->len; return n;
    case T_FSTR: ++at; n = node(E_PRINT, p); n->s = I("format"); holes(t->s, t->len, p, 0, &n->list); return n;
    case T_END: fail("E010", p, "expected a value, but the file ends here");
    default: break;
    }
    if (t->k == T_NAME) {
        if (word("true") || word("false")) { n = node(E_BOOL, p); n->n = word("true"); ++at; return n; }
        if (eat_word("nen")) return node(E_NEN, p);
        if (eat_word("_")) return node(E_VOID, p);
        if (word("if")) return if_expr();
        if (word("match")) return match_expr();
        if (word("loop") || word("while") || word("for")) return loop_expr();
        if ((word("ffi") || word("unsafe")) && op_at(1, "{")) { ++at; n = block(); n->flag |= F_UNSAFE; return n; }
        if (op_at(1, "-") && op_at(2, "{") && !peek(1)->space) {        // label- { ... }
            const char *label = t->s;
            at += 2;
            n = block();
            n->s = label;
            return n;
        }
        if (op_at(1, "-") && !peek(1)->space && (word_at(2, "for") || word_at(2, "while") || word_at(2, "loop"))) {
            const char *label = t->s;                                   // label- for ...
            at += 2;
            n = loop_expr();
            (n->k == E_FOR ? n->c : n->b)->s = label;
            return n;
        }
        const char *s = name("a name");
        Nodes targs = {0};
        Node *owner = 0;
        while (is("::")) {
            ++at;
            if (eat("<")) { type_args(&targs); continue; }
            owner = node(TY_NAME, p);
            owner->s = s;
            owner->list = targs;
            targs = (Nodes){0};
            s = name("a name after '::'");
        }
        if (is("!") && op_at(1, "(") && !tk()->space && says(s)) ++at;
        if (says(s) && is("(") && !(owner && owner->s != I("System"))) { ++at; return say(s, p); }
        if (is("{") && !no_struct && (s[0] >= 'A' && s[0] <= 'Z')) {
            ++at;
            n = node(E_STRUCT, p);
            n->s = s;
            n->args = targs;
            n->a = owner;
            while (!is("}")) {
                Node *f = node(D_FIELD, here());
                f->s = tk()->k == T_INT ? fmt("%llu", (unsigned long long)tk()->n) : 0;
                if (f->s) ++at; else f->s = name("a field");
                if (eat(":")) f->a = expr();
                else { f->a = node(E_NAME, f->p); f->a->s = f->s; }
                f->p = upto(f->p);
                push(&n->list, f);
                if (!eat(",")) break;
            }
            need("}", "after the fields");
            n->p = upto(p);
            return n;
        }
        n = node(owner ? E_PATH : E_NAME, upto(p));
        n->s = s;
        n->a = owner;
        n->args = targs;
        return n;
    }
    if (is("|") || is("||")) return closure(p);
    bool keep = no_struct;
    if (eat("(")) {
        no_struct = false;
        if (eat(")")) { no_struct = keep; return node(E_VOID, p); }
        n = expr();
        if (is(",")) {
            Node *tuple = node(E_TUPLE, p);
            push(&tuple->list, n);
            while (eat(",") && !is(")")) push(&tuple->list, expr());
            n = tuple;
        }
        need(")", "to close the parenthesis");
        no_struct = keep;
        n->p = upto(p);
        return n;
    }
    bool fix = is("~") && (op_at(1, "[") || peek(1)->k == T_STR);
    if (fix) ++at;
    if (fix && tk()->k == T_STR) { n = primary(); n->flag |= F_FIXED; n->p = upto(p); return n; }
    if (eat("[")) {
        no_struct = false;
        fix |= eat("~");
        n = node(E_LIST, p);
        n->flag = fix ? F_FIXED : 0;
        if (!is("]")) {
            Node *e = expr();
            if (eat(";")) {                     // [count; value] or [count; type]
                bool ty = like_type(0);
                n->k = E_FILL;
                n->a = e;
                if (ty) n->type = type(); else n->b = expr();
            } else {
                push(&n->list, e);
                while (eat(",") && !is("]")) push(&n->list, expr());
            }
        }
        need("]", "to close the list");
        no_struct = keep;
        n->p = upto(p);
        return n;
    }
    if (is("{")) { no_struct = false; n = block(); no_struct = keep; return n; }
    habit();
    fail("E010", p, "expected a value, but found %s", found());
}
static Node *postfix(Node *n) {
    for (;;) {
        Pos p = n->p;
        if (eat("(")) {
            Node *c = with(E_CALL, p, n, 0);
            call_args(&c->list);
            n = c;
        } else if (is("[") ) {
            ++at;
            bool keep = no_struct;
            no_struct = false;
            Node *i;
            if (is("..") || is("..=")) { i = node(E_RANGE, here()); i->flag = is("..=") ? F_INCLUSIVE : 0; ++at; if (!is("]")) i->b = expr(); }
            else i = expr();
            need("]", "after the index");
            no_struct = keep;
            n = with(E_INDEX, p, n, i);
        } else if (eat(".")) {
            Node *f = with(E_FIELD, p, n, 0);
            if (tk()->k == T_INT) { f->s = intern(fmt("%llu", (unsigned long long)tk()->n), strlen(fmt("%llu", (unsigned long long)tk()->n))); ++at; }
            else f->s = name("a field or method after '.'");
            if (is("::") && op_at(1, "<")) { at += 2; type_args(&f->args); }
            n = f;
        } else if (is("?!!") || is("?")) {
            bool plain_try = eat("?!!");
            if (!plain_try) { ++at; plain_try = !word("_"); }
            if (plain_try) n = with(E_TRY, p, n, 0);
            else { ++at; n = with(E_SWALLOW, p, n, 0); }
        } else return n;
        n->p = upto(p);
    }
}
static Node *unary(void) {
    Pos p = here();
    Node *n;
    if (is("-") || is("!") || is("!!") || (is("~") && !op_at(1, "[") && peek(1)->k != T_STR)) {
        const char *s = tk()->s;
        ++at;
        n = with(E_UNARY, p, unary(), 0);
        n->s = s == I("!!") ? I("!") : s;
        if (s == I("!!")) { Node *twice = with(E_UNARY, p, n, 0); twice->s = I("!"); n = twice; }
    } else if (eat("&")) {
        int f = eat_word("mut") ? F_MUT : 0;
        if (eat("@")) f |= F_ALIAS;
        n = with(E_REF, p, unary(), 0);
        n->flag = f;
    } else if (eat("*")) n = with(E_DEREF, p, unary(), 0);
    else if (eat("#")) {
        n = with(E_MOVE, p, unary(), 0);
        Node *a = n->a;
        while (a->k == E_FIELD) a = a->a;
        if (a->k != E_NAME) fail("E092", upto(p), "'#' moves a variable, and this is only a value");
    } else return postfix(primary());
    n->p = upto(p);
    return n;
}
static Node *binary(int level) {
    static const char *const table[][7] = {{"||"}, {"&&"}, {"==", "!=", "<", ">", "<=", ">="}, {"|"}, {"^"}, {"&"}, {"<<", ">>"}, {"+", "-"}, {"*", "/", "%"}};
    if (level == 9) {
        Node *n = unary();
        while (word("as")) {
            Pos p = n->p;
            ++at;
            Node *c = with(E_CAST, p, n, 0);
            c->type = type();
            c->p = upto(p);
            n = c;
        }
        return n;
    }
    Node *n = binary(level + 1);
    if (level == 2 && word("is")) {             // x is Pattern: a match that gives a bool
        Node *m = node(E_MATCH, n->p), *yes = node(D_ARM, n->p), *no = node(D_ARM, n->p);
        ++at;
        m->a = n;
        yes->a = pattern();
        yes->c = node(E_BOOL, n->p);
        yes->c->n = 1;
        no->a = node(P_ANY, n->p);
        no->c = node(E_BOOL, n->p);
        push(&m->list, yes);
        push(&m->list, no);
        m->p = upto(n->p);
        return m;
    }
    for (;;) {
        int i = 0;
        while (i < 7 && table[level][i] && !is(table[level][i])) ++i;
        if (i == 7 || !table[level][i]) return n;
        Pos p = n->p;
        const char *s = tk()->s;
        ++at;
        n = with(E_BINARY, p, n, binary(level + 1));
        n->s = s;
        n->p = upto(p);
        if (level == 2) {
            for (int j = 0; j < 6; ++j)
                if (is(table[2][j])) fail("E010", here(), "comparisons do not chain; join them with &&");
            return n;
        }
    }
}
static Node *expr(void) {
    Node *n = binary(0);
    if (is("..") || is("..=")) {
        Node *r = with(E_RANGE, n->p, n, 0);
        r->flag = is("..=") ? F_INCLUSIVE : 0;
        ++at;
        if (!is("]") && !is("{") && !is(")")) r->b = binary(0);
        r->p = upto(n->p);
        return r;
    }
    return n;
}

// ---- patterns ---------------------------------------------------------------------------
static Node *pattern_one(void) {
    Pos p = here();
    Node *n;
    if (eat_word("_")) return node(P_ANY, p);
    if (tk()->k == T_INT || tk()->k == T_CHAR || tk()->k == T_STR || tk()->k == T_FLOAT || is("-") || word("true") || word("false") || word("nen")) {
        n = with(P_VALUE, p, is("-") ? unary() : primary(), 0);
        if (is("..") || is("..=")) {
            n->k = P_RANGE;
            n->flag = is("..=") ? F_INCLUSIVE : 0;
            ++at;
            n->b = unary();
        }
        n->p = upto(p);
        return n;
    }
    if (is("(") || is("[")) {
        const char *end = is("(") ? ")" : "]";
        ++at;
        n = node(P_TUPLE, p);
        while (!is(end)) { push(&n->list, pattern()); if (!eat(",")) break; }
        need(end, "to close the pattern");
        n->p = upto(p);
        return n;
    }
    int f = 0;
    if (eat("#")) f = F_MOVE;
    else if (eat("&")) f = eat_word("mut") ? F_REF | F_MUT : F_REF;
    else if (eat_word("ref")) f = eat_word("mut") ? F_REF | F_MUT : F_REF;
    else if (eat_word("mut")) f = F_MUT;
    Node *owner = 0;
    const char *s = name("a pattern");
    while (eat("::")) {
        if (eat("<")) { Nodes skip = {0}; type_args(&skip); continue; }
        owner = node(TY_NAME, p);
        owner->s = s;
        s = name("a name after '::'");
    }
    if (is("(") || (is("{") && !f) || owner) {
        n = node(P_VARIANT, p);
        n->s = s;
        n->a = owner;
        if (eat("(")) {
            while (!is(")")) { push(&n->list, pattern()); if (!eat(",")) break; }
            need(")", "to close the pattern");
        } else if (eat("{")) {
            n->flag = F_NAMED;
            while (!is("}")) {
                Node *fld = node(D_FIELD, here());
                if (eat_word("_") || eat("..")) { fld->s = 0; push(&n->list, fld); eat(","); continue; }
                int ahead = is("#") ? 1 : is("&") ? (word_at(1, "mut") ? 2 : 1) : word("ref") ? (word_at(1, "mut") ? 2 : 1) : word("mut") ? 1 : 0;
                if (op_at(ahead + 1, ":") && !ahead) { fld->s = name("a field"); ++at; fld->a = pattern(); }
                else { fld->a = pattern_one(); fld->s = fld->a->s; }
                push(&n->list, fld);
                if (!eat(",")) break;
            }
            need("}", "to close the pattern");
        }
        n->p = upto(p);
        return n;
    }
    n = node(P_BIND, upto(p));
    n->s = s;
    n->flag = f;
    return n;
}
static Node *pattern(void) {
    Node *n = pattern_one();
    if (!is("|")) return n;
    Node *o = node(P_OR, n->p);
    push(&o->list, n);
    while (eat("|")) push(&o->list, pattern_one());
    o->p = upto(n->p);
    return o;
}

// ---- statements -------------------------------------------------------------------------
static Node *block(void) {
    Pos p = here();
    need("{", "to open a block");
    Node *n = node(E_BLOCK, p);
    bool keep = no_struct;
    no_struct = false;
    while (!is("}")) {
        if (tk()->k == T_END) fail("E010", p, "this block is never closed");
        if (eat(";")) continue;
        push(&n->list, statement());
    }
    n->n = (u64)at;
    n->f = tk()->p.at + 1;              // where the block ends, for the record of lifetimes
    ++at;
    no_struct = keep;
    return n;
}
static Node *let(void) {
    Pos p = here();
    ++at;
    Node *n = node(S_LET, p);
    for (;;) {
        if (eat_word("const")) n->flag |= F_CONST;
        else if (eat_word("mut")) n->flag |= F_MUT;
        else if (eat_word("must_consume")) n->flag |= F_LINEAR;
        else if (eat("$")) n->flag |= F_ONCE;
        else if (eat("^")) n->flag |= F_GLOBAL;
        else if (is("!!")) fail("E020", here(), "a declaration cannot bail. Declare the variable first, then write '!!name;'");
        else if (eat("!")) n->flag |= F_PASS;
        else if (eat("~")) n->flag |= eat("!") ? F_FROZEN : F_ISOLATED;
        else break;
    }
    if (is("(") || is("[") || (tk()->k == T_NAME && op_at(1, "{"))) n->b = pattern();
    else {
        n->s = name("a variable name");
        n->p = upto(p);
        if (is("[")) {                          // lt data[~10; i32];
            Pos q = here();
            n->type = type();
            if (n->type->k == TY_LIST) fail("E010", q, "give the length, like name[8; i32]");
        } else if (eat("(")) {                  // lt data(~3; i32, f32, bool);
            Pos q = here();
            if (!eat("~")) fail("E012", q, "tuples have a fixed size; write (~%llu; ...)", (unsigned long long)tk()->n);
            Node *len = unary();
            need(";", "between the length and the types");
            n->type = node(TY_TUPLE, q);
            do push(&n->type->list, type()); while (eat(","));
            need(")", "after the types");
            if (len->k != E_INT || (int)len->n != n->type->list.n) fail("E012", len->p, "this tuple lists %d types", n->type->list.n);
        } else if (eat(":")) n->type = type();
    }
    if (eat("=")) n->a = expr();
    else if (!n->type) fail("E013", upto(p), "'%s' needs a value or a type", n->s ? n->s : "this pattern");
    n->p = upto(p);
    return n;
}
static int passes;                              // counts markers that carry a value
static Node *marker(void) {
    Pos p = here();
    Node *n = node(S_PASS, p);
    if (eat("-")) n->s = I("fn");
    else if (eat("%")) {
        if (tk()->k == T_INT) { n->n = tk()->n; ++at; if (!n->n) fail("E060", upto(p), "a repeater counts from 1"); }
        else if (eat(":")) n->type = type();
        else if (tk()->k == T_NAME) { n->s = tk()->s; ++at; }
        else n->n = 1;
        if (is("^")) fail("E060", upto(p), "'^' already goes all the way out, so it cannot be repeated");
    }
    if (eat("!!")) n->flag = F_BAIL;
    else need("!", "to pass a value");
    n->p = upto(p);
    if (!is(";") && !is("}")) { n->a = expr(); ++passes; }
    n->p = upto(p);
    return n;
}
static Node *statement(void) {
    Pos p = here();
    Node *n;
    bool open = false;          // ends with a brace, so no semicolon is needed
    if (word("lt")) n = let();
    else if (is("!") || is("!!") || is("%") || (is("-") && (op_at(1, "!") || op_at(1, "!!")))) n = marker();
    else if (is("^")) fail("E104", p, "'^' makes a global, and a function's variables cannot become global");
    else if (is("$")) {
        ++at;
        if (is("{")) { n = with(S_GUARD, p, block(), 0); open = true; }
        else if (eat_word("defer")) {
            Node *b = node(E_BLOCK, p);
            push(&b->list, statement());
            --at;                               // the inner statement read our semicolon
            if (!is(";")) ++at;
            n = with(S_GUARD, p, b, 0);
        } else { n = with(S_CONSUME, p, postfix(primary()), 0); n->p = upto(p); }
    } else if (is("~") && (op_at(1, "!") || peek(1)->k == T_NAME)) {
        ++at;
        n = node(S_LOCK, p);
        n->flag = eat("!") ? F_FROZEN : F_ISOLATED;
        n->s = name("a variable");
        n->p = upto(p);
    } else if ((word("mut") || word("const")) && peek(1)->k == T_NAME) {
        n = node(word("mut") ? S_MUT : S_CONST, p);
        ++at;
        do { Node *v = node(E_NAME, here()); v->s = name("a variable"); push(&n->list, v); } while (eat(","));
    } else if ((word("let") || word("var") || word("int") || word("auto")) && peek(1)->k == T_NAME) {
        fail("E014", p, "a variable is declared with 'lt': lt %s = ...;", word_at(1, "mut") ? "mut x" : peek(1)->s);
    } else if (word("return") || word("break") || word("continue")) {
        const char *s = tk()->s;
        fail("E014", p, "EMP has no '%s'. %s", s, s[0] == 'r' ? "Write '!!value;' to leave a function with a value" : s[0] == 'b' ? "Write '%loop!!;' to leave the loop" : "Write '%loop!;' to start the next round");
    } else {
        // A statement that starts with a block ends with it, so the next line is never read as `* x` or `% x`.
        bool label = tk()->k == T_NAME && op_at(1, "-") && !peek(1)->space && (op_at(2, "{") || word_at(2, "for") || word_at(2, "while") || word_at(2, "loop"));
        bool block_first = label || is("{") || word("if") || word("match") || word("while") || word("for") || word("loop");
        Node *e = block_first ? primary() : expr();
        if (block_first && is(".")) e = postfix(e);
        static const char *const ops[] = {"=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", 0};
        int i = 0;
        while (ops[i] && !is(ops[i])) ++i;
        if (ops[i]) {
            ++at;
            n = with(S_ASSIGN, p, e, expr());
            if (i) n->s = intern(ops[i], strlen(ops[i]) - 1);
        } else {
            n = with(S_EXPR, p, e, 0);
            open = e->k == E_BLOCK || e->k == E_IF || e->k == E_MATCH || e->k == E_WHILE || e->k == E_FOR || e->k == E_LOOP;
        }
        n->p = upto(p);
    }
    if (is(")")) return n;                      // the statement inside defer (...)
    if (!eat(";") && !open) {
        habit();
        if (n->k == S_EXPR && n->a->k == E_CALL && n->a->a->k == E_NAME && is("{") && (!strcmp(n->a->a->s, "elif") || !strcmp(n->a->a->s, "elseif"))) fail("E014", n->a->a->p, "EMP has no '%s'. Write 'else if'", n->a->a->s);
        if (is("}") && n->k == S_EXPR && n->a->k != E_CALL) fail("E037", n->p, "this value is not used. To pass it out of the scope, write '!' before it and ';' after it");
        Pos q = at ? toks.at[at - 1].p : p;
        q.at += q.len;
        q.len = 1;
        fail("E010", q, "expected ';' to end this statement");
    }
    return n;
}

// ---- items ------------------------------------------------------------------------------
static void bounds(Nodes *out) {
    do {
        bool no = eat("!");
        Node *b = type();
        if (no) b->flag |= F_STRICT;
        push(out, b);
    } while (eat("+"));
}
static void generics(Nodes *out) {
    if (!eat("<")) return;
    while (!is(">")) {
        Node *g = node(D_PARAM, here());
        if (eat_word("const")) { g->flag = F_CONST; g->s = name("a constant's name"); need(":", "and its type"); g->type = type(); }
        else { g->s = name("a type parameter"); if (eat(":")) bounds(&g->list); }
        push(out, g);
        if (!eat(",")) break;
    }
    close_angle();
}
static void where(Nodes *gens) {
    if (!eat_word("where")) return;
    do {
        Pos p = here();
        const char *s = name("a type parameter");
        need(":", "before the contracts it must meet");
        Node *g = 0;
        for (int i = 0; i < gens->n; ++i) if (gens->at[i]->s == s) g = gens->at[i];
        if (!g) fail("E010", p, "'%s' is not a type parameter here", s);
        bounds(&g->list);
    } while (eat(",") && !is("{"));
}
static Node *function(int flags) {
    Pos p = here();
    ++at;
    Node *n = node(D_FN, p);
    n->flag = flags;
    n->s = name("a function name");
    n->p = upto(p);
    generics(&n->args);
    need("(", "to list the parameters");
    bool defaults = false;
    while (!is(")")) {
        Node *a = node(D_PARAM, here());
        if (eat_word("mut")) a->flag = F_MUT;
        a->s = name("a parameter");
        need(":", "and the parameter's type; parameters always have one");
        if (eat("#")) { a->flag |= F_MOVE; if (is("&")) fail("E103", here(), "a parameter either moves a value or borrows it, not both"); }
        a->type = type();
        if (eat("=")) { a->a = expr(); defaults = true; }
        else if (defaults) fail("E105", a->p, "parameters with default values come last");
        a->p = upto(a->p);
        push(&n->params, a);
        if (!eat(",")) break;
    }
    need(")", "after the parameters");
    if (eat(":")) n->type = type();
    if (eat_word("from")) {
        n->c = node(TY_TUPLE, here());
        do { Node *f = node(E_NAME, here()); f->s = name("a parameter"); push(&n->c->list, f); } while (eat(","));
    }
    where(&n->args);
    if (flags & F_EXTERN) { need(";", "after the declaration"); return n; }
    if (eat("->")) { n->flag |= F_ARROW; n->a = expr(); if (is("{")) fail("E014", n->a->p, "a result type is written after ':', like fn f(a: i32): i32 { ... }"); need(";", "after the function's value"); }
    else if (is("{")) {
        int before = passes;
        n->b = block();
        if (!n->type && passes == before) n->type = node(TY_VOID, n->p);      // passes no value at all
    }
    else if (is(";")) ++at;                      // a contract's requirement
    else fail("E010", here(), "expected the function's body, but found %s", found());
    return n;
}
static void fields(Node *n) {
    if (eat("(")) {
        while (!is(")")) {
            Node *f = node(D_FIELD, here());
            if (eat_word("pub")) f->flag = F_PUB;
            f->s = intern(fmt("%d", n->list.n), strlen(fmt("%d", n->list.n)));
            f->type = type();
            push(&n->list, f);
            if (!eat(",")) break;
        }
        need(")", "after the fields");
    } else if (eat("{")) {
        n->flag |= F_NAMED;
        while (!is("}")) {
            Node *f = node(D_FIELD, here());
            if (eat_word("pub")) f->flag = F_PUB;
            f->s = name("a field");
            need(":", "and the field's type");
            f->type = type();
            f->p = upto(f->p);
            for (int i = 0; i < n->list.n; ++i) if (n->list.at[i]->s == f->s) { explain(n->list.at[i]->p, "the first one is here"); fail("E015", f->p, "there are two fields called '%s'", f->s); }
            push(&n->list, f);
            if (!eat(",") && !eat(";")) break;
        }
        need("}", "after the fields");
    }
}
static void item(File *f, Nodes *out, int flags);
static void bind_body(Node *n) {
    need("{", "to list the functions");
    while (!is("}")) {
        int f = eat_word("pub") ? F_PUB : 0;
        if (eat("$")) { if (n->b) fail("E016", here(), "a type has one destructor"); n->b = block(); continue; }
        if (eat_word("pure")) {}
        if (word("fn")) { push(&n->list, function(f)); continue; }
        Pos p = here();
        bool con = eat_word("const");
        if (!con && !eat_word("type")) fail("E010", p, "expected a function, but found %s", found());
        Node *d = node(con ? D_CONST : D_TYPE, p);
        d->s = name("a name");
        if (con && eat(":")) d->type = type();
        if (eat("=")) { if (con) d->a = expr(); else d->type = type(); }
        need(";", "after the declaration");
        push(&n->list, d);
    }
    ++at;
}
static void import(File *f, Nodes *out) {
    Pos p = here();
    ++at;
    Nodes names = {0};
    if (eat("{")) {
        while (!is("}")) { Node *n = node(E_NAME, here()); n->s = name("a name to import"); push(&names, n); if (!eat(",")) break; }
        need("}", "after the names");
    } else { Node *n = node(E_NAME, here()); n->s = name("a name to import"); push(&names, n); }
    if (!eat_word("from")) fail("E010", here(), "expected 'from', but found %s", found());
    Pos q = here();
    const char *path;
    if (tk()->k == T_STR) { path = fmt("%.*s", tk()->len, tk()->s); ++at; }
    else {
        path = name("a module");
        while (eat("::") || eat(".")) path = fmt("%s/%s", path, name("a module"));
    }
    q = upto(q);
    need(";", "after the import");
    if (!strncmp(path, "std", 3) && (path[3] == '/' || !path[3])) return;       // always available
    static VEC(File *) loaded;
    static VEC(Nodes) contents;
    File got = {0};
    if (!read_module(f->name, path, &got)) fail("E400", q, "there is no module '%s' next to this file", path);
    int i = 0;
    while (i < loaded.n && strcmp(loaded.at[i]->name, got.name)) ++i;
    if (i == loaded.n) {
        File *keep = mem(sizeof *keep);
        *keep = got;
        push(&loaded, keep);
        push(&contents, ((Nodes){0}));
        Toks t = toks;
        int a = at;
        Nodes items = {0};
        parse_file(keep, &items);
        toks = t;
        at = a;
        contents.at[i] = items;
        for (int j = 0; j < items.n; ++j) push(out, items.at[j]);
    }
    for (int j = 0; j < names.n; ++j) {
        Node *hit = 0;
        for (int k = 0; k < contents.at[i].n; ++k)
            if (contents.at[i].at[k]->s == names.at[j]->s) hit = contents.at[i].at[k];
        if (!hit) fail("E400", names.at[j]->p, "module '%s' has nothing called '%s'", path, names.at[j]->s);
        if (!(hit->flag & F_PUB)) { explain(hit->p, "add 'pub' here to share it"); fail("E401", names.at[j]->p, "'%s' is private to module '%s'", names.at[j]->s, path); }
    }
    (void)p;
}
static void item(File *f, Nodes *out, int flags) {
    while (eat("@")) {
        const char *s = name("an annotation");
        if (!strcmp(s, "test")) flags |= F_TEST;
        if (eat("(")) while (!eat(")")) ++at;
    }
    if (eat_word("pub")) flags |= F_PUB;
    if (word("use")) { import(f, out); return; }
    Pos p = here();
    Node *n = 0;
    if (word("pure") && word_at(1, "fn")) ++at;
    if (word("chaos") && word_at(1, "fn")) { ++at; flags |= F_CHAOS; }
    if (word("fn")) n = function(flags);
    else if (eat_word("struct")) {
        n = node(D_STRUCT, p);
        n->s = name("a struct's name");
        n->p = upto(p);
        n->flag = flags;
        generics(&n->args);
        fields(n);
        eat(";");
    } else if (eat_word("enum")) {
        n = node(D_ENUM, p);
        n->s = name("an enum's name");
        n->p = upto(p);
        n->flag = flags;
        generics(&n->args);
        need("{", "to list the variants");
        while (!is("}")) {
            Node *v = node(D_VARIANT, here());
            v->s = name("a variant");
            fields(v);
            push(&n->list, v);
            if (!eat(",")) break;
        }
        need("}", "after the variants");
        eat(";");
    } else if (eat_word("bind")) {
        n = node(D_BIND, p);
        generics(&n->args);
        n->type = type();
        if (eat_word("to")) n->a = type();
        n->p = upto(p);
        where(&n->args);
        bind_body(n);
    } else if (eat_word("contract")) {
        n = node(D_CONTRACT, p);
        n->s = name("a contract's name");
        n->p = upto(p);
        n->flag = flags;
        generics(&n->args);
        if (eat(":")) bounds(&n->params);
        bind_body(n);
    } else if (word("lt") || word("const")) {
        bool lt = word("lt");
        ++at;
        if (lt && !eat_word("const")) fail("E017", p, "outside functions only constants can be declared: lt const NAME = value;");
        n = node(D_CONST, p);
        n->s = name("a constant's name");
        n->p = upto(p);
        n->flag = flags;
        if (eat(":")) n->type = type();
        need("=", "and the constant's value");
        n->a = expr();
        need(";", "after the constant");
    } else if (word("type") || (word("strict") && word_at(1, "type"))) {
        if (eat_word("strict")) flags |= F_STRICT;
        ++at;
        n = node(D_TYPE, p);
        n->s = name("a type's name");
        n->p = upto(p);
        n->flag = flags;
        need("=", "and the type it stands for");
        n->type = type();
        need(";", "after the type");
    } else if (eat_word("extern")) {
        if (tk()->k == T_STR) ++at;
        need("{", "to list the foreign functions");
        while (!eat("}")) { int e = eat_word("pub") ? F_PUB : 0; if (!word("fn")) fail("E010", here(), "expected 'fn', but found %s", found()); push(out, function(e | F_EXTERN)); }
        return;
    } else fail("E010", p, "expected a function, struct, enum, contract or bind, but found %s", found());
    push(out, n);
}
void parse_file(File *f, Nodes *items) {
    toks = lex(f, 0, (int)strlen(f->text));
    at = 0;
    while (tk()->k != T_END) if (!eat(";")) item(f, items, 0);
}

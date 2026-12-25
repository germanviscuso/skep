/*
 * compile.c - the bootstrap compiler: source text to methods.
 *
 * One pass, recursive descent, emitting bytecode as it parses. It works in
 * two stages so that it never has to worry about the collector:
 *
 *   1. Parse into C structures (Proto) allocated from an arena. No heap
 *      objects are created, so nothing can move underneath the parser.
 *   2. Materialise the finished Proto tree into method objects, rooting
 *      every intermediate value on the vat's root stack.
 *
 * This compiler exists to bootstrap. It is exposed to Skep code as a
 * primitive in M1 and is meant to be replaced by a compiler written in Skep
 * and living in the image.
 *
 * Grammar (the syntax is a placeholder; see SPEC.md):
 *
 *   statement  = ["^"] expr
 *   expr       = IDENT ":=" expr | keyword
 *   keyword    = [binary] { KEYWORD binary }
 *   binary     = unary { BINOP unary }
 *   unary      = primary { IDENT }
 *   primary    = IDENT | literal | "(" expr ")" | object | block | array
 *   object     = "(" "|" { slot "." } "|" ")"
 *   slot       = IDENT ["*"] [ "=" value | ":=" expr ]
 *              | BINOP IDENT "=" method
 *              | { KEYWORD IDENT } "=" method
 *   value      = method | expr
 *   method     = "(" [ "|" { IDENT } "|" ] { statement "." } ")"
 *   block      = "[" { ":" IDENT } ["|"] [ "|" { IDENT } "|" ] statements "]"
 *   array      = "{" { expr "." } "}"
 */
#include "vm.h"

#include <ctype.h>
#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

enum {
    TK_EOF,
    TK_IDENT,
    TK_KEYWORD,
    TK_BINOP,
    TK_INT,
    TK_FLOAT,
    TK_STRING,
    TK_SYMBOL,
    TK_ASSIGN,
    TK_LPAREN,
    TK_RPAREN,
    TK_LBRACK,
    TK_RBRACK,
    TK_LBRACE,
    TK_RBRACE,
    TK_DOT,
    TK_CARET,
    TK_BAR,
    TK_COLON
};

typedef struct Tok {
    int type;
    size_t start, len;
    int64_t ival;
    double fval;
    char *sval;
    size_t slen;
} Tok;

#define MAX_LOCALS 64
#define MAX_SLOTS 255
#define MAX_LITS 255
#define MAX_DEPTH 240
#define MAX_NESTING 200

typedef struct Proto Proto;

typedef struct MapTmpl {
    int n;
    char *names[MAX_SLOTS];
    size_t lens[MAX_SLOTS];
    uint8_t flags[MAX_SLOTS];
} MapTmpl;

enum { L_INT, L_FLOAT, L_STRING, L_SYMBOL, L_PROTO, L_MAP };

typedef struct Lit {
    int kind;
    int64_t i;
    double f;
    char *s;
    size_t slen;
    Proto *proto;
    MapTmpl *map;
} Lit;

struct Proto {
    Proto *parent; /* enclosing function, for blocks only */
    int is_block, is_toplevel;
    char *names[MAX_LOCALS];
    size_t name_lens[MAX_LOCALS];
    int nargs, ntemps;
    uint8_t *code;
    int ncode, capcode;
    Lit *lits;
    int nlits, caplits;
    int depth, maxdepth;
    char *name;
    char *src;
    size_t srclen;
};

typedef struct ArenaBlock {
    struct ArenaBlock *next;
} ArenaBlock;

typedef struct Comp {
    Vat *v;
    const char *src;
    size_t len, pos;
    Tok tok;
    Proto *fn;
    int nesting; /* how deep the parser's own recursion is */
    ArenaBlock *arena;
    jmp_buf jb;
} Comp;

/* ------------------------------------------------------------------ arena */

static void *aalloc(Comp *c, size_t n)
{
    ArenaBlock *b = calloc(1, sizeof(ArenaBlock) + n + 8);
    if (!b)
        vat_fatal("out of memory");
    b->next = c->arena;
    c->arena = b;
    return b + 1;
}

static char *adup(Comp *c, const char *s, size_t n)
{
    char *d = aalloc(c, n + 1);
    memcpy(d, s, n);
    return d;
}

static void arena_free(Comp *c)
{
    while (c->arena) {
        ArenaBlock *b = c->arena;
        c->arena = b->next;
        free(b);
    }
}

static void cerror(Comp *c, const char *fmt, ...)
{
    char msg[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    int line = 1;
    for (size_t i = 0; i < c->tok.start && i < c->len; i++)
        if (c->src[i] == '\n')
            line++;
    vat_error(c->v, "line %d: %s", line, msg);
    longjmp(c->jb, 1);
}

/* ------------------------------------------------------------------ lexer */

static int is_binchar(int ch) { return ch && strchr("+-*/<>=~,@%&?!\\", ch); }
static int is_idstart(int ch) { return isalpha(ch) || ch == '_'; }
static int is_idchar(int ch) { return isalnum(ch) || ch == '_'; }

static int peekch(Comp *c, size_t off)
{
    return c->pos + off < c->len ? (unsigned char)c->src[c->pos + off] : 0;
}

static void lex_number(Comp *c, Tok *t)
{
    char buf[64];
    size_t s = c->pos;
    int isfloat = 0;
    if (peekch(c, 0) == '-')
        c->pos++;
    while (isdigit(peekch(c, 0)))
        c->pos++;
    if (peekch(c, 0) == '.' && isdigit(peekch(c, 1))) {
        isfloat = 1;
        c->pos++;
        while (isdigit(peekch(c, 0)))
            c->pos++;
    }
    int e = peekch(c, 0), e1 = peekch(c, 1);
    if ((e == 'e' || e == 'E') &&
        (isdigit(e1) || ((e1 == '-' || e1 == '+') && isdigit(peekch(c, 2))))) {
        isfloat = 1;
        c->pos += 2;
        while (isdigit(peekch(c, 0)))
            c->pos++;
    }
    t->len = c->pos - s;
    if (t->len >= sizeof buf)
        cerror(c, "number literal is too long");
    memcpy(buf, c->src + s, t->len);
    buf[t->len] = 0;
    if (isfloat) {
        t->type = TK_FLOAT;
        t->fval = strtod(buf, NULL);
    } else {
        errno = 0;
        long long x = strtoll(buf, NULL, 10);
        if (errno || x > SMALLINT_MAX || x < SMALLINT_MIN)
            cerror(c, "integer literal is too large");
        t->type = TK_INT;
        t->ival = x;
    }
}

static void lex_string(Comp *c, Tok *t)
{
    size_t cap = 32, n = 0;
    char *buf = aalloc(c, cap);
    c->pos++;
    for (;;) {
        if (c->pos >= c->len)
            cerror(c, "unterminated string");
        char ch = c->src[c->pos++];
        if (ch == '\'') {
            if (peekch(c, 0) != '\'')
                break;
            c->pos++;
        } else if (ch == '\\' && c->pos < c->len) {
            char e = c->src[c->pos++];
            ch = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e;
        }
        if (n + 1 >= cap) {
            char *nb = aalloc(c, cap * 2);
            memcpy(nb, buf, n);
            buf = nb;
            cap *= 2;
        }
        buf[n++] = ch;
    }
    t->type = TK_STRING;
    t->sval = buf;
    t->slen = n;
    t->len = c->pos - t->start;
}

static void next(Comp *c)
{
    int prev = c->tok.type;
    int after_operand = prev == TK_IDENT || prev == TK_INT || prev == TK_FLOAT ||
                        prev == TK_STRING || prev == TK_SYMBOL ||
                        prev == TK_RPAREN || prev == TK_RBRACK ||
                        prev == TK_RBRACE;
    for (;;) {
        int ch = peekch(c, 0);
        if (ch && isspace(ch)) {
            c->pos++;
        } else if (ch == '"') {
            c->tok.start = c->pos;
            c->pos++;
            while (c->pos < c->len && c->src[c->pos] != '"')
                c->pos++;
            if (c->pos >= c->len)
                cerror(c, "unterminated comment");
            c->pos++;
        } else {
            break;
        }
    }
    Tok *t = &c->tok;
    memset(t, 0, sizeof *t);
    t->start = c->pos;
    int ch = peekch(c, 0);
    if (c->pos >= c->len) {
        t->type = TK_EOF;
        return;
    }
    if (is_idstart(ch)) {
        while (is_idchar(peekch(c, 0)))
            c->pos++;
        if (peekch(c, 0) == ':' && peekch(c, 1) != '=') {
            c->pos++;
            t->type = TK_KEYWORD;
        } else {
            t->type = TK_IDENT;
        }
        t->len = c->pos - t->start;
        return;
    }
    if (isdigit(ch) || (ch == '-' && isdigit(peekch(c, 1)) && !after_operand)) {
        lex_number(c, t);
        return;
    }
    if (ch == '\'') {
        lex_string(c, t);
        return;
    }
    if (ch == '#') {
        c->pos++;
        size_t s = c->pos;
        if (is_idstart(peekch(c, 0)))
            while (is_idchar(peekch(c, 0)) || peekch(c, 0) == ':')
                c->pos++;
        else
            while (is_binchar(peekch(c, 0)))
                c->pos++;
        if (c->pos == s)
            cerror(c, "expected a name after '#'");
        t->type = TK_SYMBOL;
        t->sval = adup(c, c->src + s, c->pos - s);
        t->slen = c->pos - s;
        t->len = c->pos - t->start;
        return;
    }
    c->pos++;
    t->len = 1;
    switch (ch) {
    case '(':
        t->type = TK_LPAREN;
        return;
    case ')':
        t->type = TK_RPAREN;
        return;
    case '[':
        t->type = TK_LBRACK;
        return;
    case ']':
        t->type = TK_RBRACK;
        return;
    case '{':
        t->type = TK_LBRACE;
        return;
    case '}':
        t->type = TK_RBRACE;
        return;
    case '.':
        t->type = TK_DOT;
        return;
    case '^':
        t->type = TK_CARET;
        return;
    case '|':
        t->type = TK_BAR;
        return;
    case ':':
        if (peekch(c, 0) == '=') {
            c->pos++;
            t->len = 2;
            t->type = TK_ASSIGN;
        } else {
            t->type = TK_COLON;
        }
        return;
    default:
        break;
    }
    if (is_binchar(ch)) {
        while (is_binchar(peekch(c, 0)))
            c->pos++;
        t->type = TK_BINOP;
        t->len = c->pos - t->start;
        return;
    }
    cerror(c, "unexpected character '%c'", ch);
}

static int peek_type(Comp *c)
{
    size_t pos = c->pos;
    Tok save = c->tok;
    next(c);
    int t = c->tok.type;
    c->tok = save;
    c->pos = pos;
    return t;
}

static const char *tok_text(Comp *c) { return c->src + c->tok.start; }

static int tok_is_binop(Comp *c, const char *op)
{
    return c->tok.type == TK_BINOP && c->tok.len == strlen(op) &&
           memcmp(tok_text(c), op, c->tok.len) == 0;
}

static void expect(Comp *c, int type, const char *what)
{
    if (c->tok.type != type)
        cerror(c, "expected %s", what);
    next(c);
}

/* ---------------------------------------------------------------- emitter */

static Proto *new_proto(Comp *c, Proto *parent, int is_block)
{
    Proto *p = aalloc(c, sizeof *p);
    p->parent = parent;
    p->is_block = is_block;
    return p;
}

static void emit(Comp *c, int byte)
{
    Proto *p = c->fn;
    if (p->ncode == p->capcode) {
        int ncap = p->capcode ? p->capcode * 2 : 64;
        uint8_t *nc = aalloc(c, (size_t)ncap);
        if (p->ncode)
            memcpy(nc, p->code, (size_t)p->ncode);
        p->code = nc;
        p->capcode = ncap;
    }
    p->code[p->ncode++] = (uint8_t)byte;
}

static void adjust(Comp *c, int delta)
{
    Proto *p = c->fn;
    p->depth += delta;
    if (p->depth > p->maxdepth)
        p->maxdepth = p->depth;
    if (p->depth > MAX_DEPTH)
        cerror(c, "expression is nested too deeply");
}

static void op(Comp *c, int opcode, int delta)
{
    emit(c, opcode);
    adjust(c, delta);
}

static int add_lit(Comp *c, Lit lit)
{
    Proto *p = c->fn;
    for (int i = 0; i < p->nlits; i++) {
        Lit *e = &p->lits[i];
        if (e->kind != lit.kind)
            continue;
        if (lit.kind == L_INT && e->i == lit.i)
            return i;
        if (lit.kind == L_SYMBOL && e->slen == lit.slen &&
            memcmp(e->s, lit.s, lit.slen) == 0)
            return i;
    }
    if (p->nlits == MAX_LITS)
        cerror(c, "too many literals in one method (the limit is %d)",
               MAX_LITS);
    if (p->nlits == p->caplits) {
        int ncap = p->caplits ? p->caplits * 2 : 16;
        Lit *nl = aalloc(c, (size_t)ncap * sizeof(Lit));
        if (p->nlits)
            memcpy(nl, p->lits, (size_t)p->nlits * sizeof(Lit));
        p->lits = nl;
        p->caplits = ncap;
    }
    p->lits[p->nlits] = lit;
    return p->nlits++;
}

static int sym_lit(Comp *c, const char *s, size_t n)
{
    Lit lit;
    memset(&lit, 0, sizeof lit);
    lit.kind = L_SYMBOL;
    lit.s = adup(c, s, n);
    lit.slen = n;
    return add_lit(c, lit);
}

static void emit_send(Comp *c, const char *sel, size_t n, int argc)
{
    if (sel[0] == '_') {
        int p = prim_find(sel, n, argc);
        if (p < 0)
            cerror(c, "unknown primitive '%.*s'", (int)n, sel);
        emit(c, OP_PRIM);
        emit(c, p);
    } else {
        emit(c, OP_SEND);
        emit(c, sym_lit(c, sel, n));
    }
    emit(c, argc);
    adjust(c, -argc);
}

static void add_local(Comp *c, const char *s, size_t n, int is_arg)
{
    Proto *p = c->fn;
    int count = p->nargs + p->ntemps;
    if (count == MAX_LOCALS)
        cerror(c, "too many arguments and temporaries (the limit is %d)",
               MAX_LOCALS);
    for (int i = 0; i < count; i++)
        if (p->name_lens[i] == n && memcmp(p->names[i], s, n) == 0)
            cerror(c, "'%.*s' is declared twice", (int)n, s);
    p->names[count] = adup(c, s, n);
    p->name_lens[count] = n;
    if (is_arg)
        p->nargs++;
    else
        p->ntemps++;
}

/* Find a variable in this function or, for blocks, the enclosing ones. */
static int resolve(Comp *c, const char *s, size_t n, int *depth)
{
    int d = 0;
    for (Proto *p = c->fn; p; p = p->parent, d++) {
        for (int i = p->nargs + p->ntemps - 1; i >= 0; i--)
            if (p->name_lens[i] == n && memcmp(p->names[i], s, n) == 0) {
                *depth = d;
                return i;
            }
        if (!p->is_block)
            break;
    }
    return -1;
}

static int word_is(const char *s, size_t n, const char *w)
{
    return strlen(w) == n && memcmp(s, w, n) == 0;
}

/* ----------------------------------------------------------------- parser */

static void parse_expr(Comp *c);
static void parse_body(Comp *c, int terminator, const char *what);

static void parse_temps(Comp *c)
{
    next(c); /* | */
    while (c->tok.type == TK_IDENT) {
        add_local(c, tok_text(c), c->tok.len, 0);
        next(c);
        if (c->tok.type == TK_DOT)
            next(c);
    }
    expect(c, TK_BAR, "'|' to close the temporaries");
}

static void parse_block(Comp *c)
{
    Proto *outer = c->fn;
    Proto *b = new_proto(c, outer, 1);
    b->is_toplevel = outer->is_toplevel;
    b->name = outer->name;
    next(c); /* [ */
    c->fn = b;
    while (c->tok.type == TK_COLON) {
        next(c);
        if (c->tok.type != TK_IDENT)
            cerror(c, "expected a parameter name after ':'");
        add_local(c, tok_text(c), c->tok.len, 1);
        next(c);
    }
    if (b->nargs > 0 && c->tok.type != TK_RBRACK)
        expect(c, TK_BAR, "'|' after the block parameters");
    if (c->tok.type == TK_BAR)
        parse_temps(c);
    parse_body(c, TK_RBRACK, "']' to close the block");
    next(c);
    c->fn = outer;

    Lit lit;
    memset(&lit, 0, sizeof lit);
    lit.kind = L_PROTO;
    lit.proto = b;
    int k = add_lit(c, lit);
    emit(c, OP_MAKE_BLOCK);
    emit(c, k);
    adjust(c, 1);
}

/*
 * The current token is "(" and the next is "|". Decide whether this is a
 * method with temporaries, "( | t | code )", or a data object, "(| slots |)",
 * by finding the closing bar and looking at what follows it.
 */
static int paren_bar_is_method(Comp *c)
{
    size_t pos = c->pos;
    Tok save = c->tok;
    int depth = 0, result = 0;
    next(c);
    next(c);
    for (;;) {
        int t = c->tok.type;
        if (t == TK_EOF)
            break;
        if (t == TK_LPAREN || t == TK_LBRACK || t == TK_LBRACE) {
            depth++;
        } else if (t == TK_RPAREN || t == TK_RBRACK || t == TK_RBRACE) {
            if (depth-- == 0)
                break;
        } else if (t == TK_BAR && depth == 0) {
            next(c);
            result = c->tok.type != TK_RPAREN;
            break;
        }
        next(c);
    }
    c->tok = save;
    c->pos = pos;
    return result;
}

static void parse_method(Comp *c, const char *sel, size_t n, char **args,
                         size_t *arglens, int nargs, size_t slot_start)
{
    Proto *outer = c->fn;
    Proto *m = new_proto(c, NULL, 0);
    m->name = adup(c, sel, n);
    c->fn = m;
    for (int i = 0; i < nargs; i++)
        add_local(c, args[i], arglens[i], 1);
    next(c); /* ( */
    if (c->tok.type == TK_BAR)
        parse_temps(c);
    parse_body(c, TK_RPAREN, "')' to close the method");
    size_t end = c->tok.start + 1;
    next(c);
    m->src = adup(c, c->src + slot_start, end - slot_start);
    m->srclen = end - slot_start;
    c->fn = outer;

    Lit lit;
    memset(&lit, 0, sizeof lit);
    lit.kind = L_PROTO;
    lit.proto = m;
    int k = add_lit(c, lit);
    emit(c, OP_PUSH_LIT);
    emit(c, k);
    adjust(c, 1);
}

static void add_slot(Comp *c, MapTmpl *m, const char *s, size_t n, int flags)
{
    for (int i = 0; i < m->n; i++)
        if (m->lens[i] == n && memcmp(m->names[i], s, n) == 0)
            cerror(c, "slot '%.*s' is defined twice", (int)n, s);
    m->names[m->n] = adup(c, s, n);
    m->lens[m->n] = n;
    m->flags[m->n] = (uint8_t)flags;
    m->n++;
}

static void parse_slot(Comp *c, MapTmpl *m)
{
    Tok t = c->tok;
    const char *s = c->src + t.start;
    char sel[256];
    size_t n = 0;
    char *args[16];
    size_t arglens[16];
    int nargs = 0;

    if (t.type == TK_IDENT) {
        int flags = 0;
        next(c);
        if (tok_is_binop(c, "*")) {
            flags |= SLOT_PARENT;
            next(c);
        }
        if (c->tok.type == TK_ASSIGN) {
            next(c);
            parse_expr(c);
            flags |= SLOT_ASSIGNABLE;
        } else if (tok_is_binop(c, "=")) {
            next(c);
            if (c->tok.type == TK_LPAREN &&
                (peek_type(c) != TK_BAR || paren_bar_is_method(c)))
                parse_method(c, s, t.len, NULL, NULL, 0, t.start);
            else
                parse_expr(c);
        } else {
            op(c, OP_PUSH_NIL, 1);
            flags |= SLOT_ASSIGNABLE;
        }
        add_slot(c, m, s, t.len, flags);
        return;
    }

    if (t.type == TK_BINOP) {
        memcpy(sel, s, t.len < sizeof sel ? t.len : sizeof sel - 1);
        n = t.len < sizeof sel ? t.len : sizeof sel - 1;
        next(c);
        if (c->tok.type != TK_IDENT)
            cerror(c, "expected an argument name after '%.*s'", (int)n, sel);
        args[0] = adup(c, tok_text(c), c->tok.len);
        arglens[0] = c->tok.len;
        nargs = 1;
        next(c);
    } else if (t.type == TK_KEYWORD) {
        while (c->tok.type == TK_KEYWORD) {
            if (n + c->tok.len >= sizeof sel || nargs == 16)
                cerror(c, "selector is too long");
            memcpy(sel + n, tok_text(c), c->tok.len);
            n += c->tok.len;
            next(c);
            if (c->tok.type != TK_IDENT)
                cerror(c, "expected an argument name after the keyword");
            args[nargs] = adup(c, tok_text(c), c->tok.len);
            arglens[nargs] = c->tok.len;
            nargs++;
            next(c);
        }
    } else {
        cerror(c, "expected a slot definition");
    }
    if (!tok_is_binop(c, "="))
        cerror(c, "expected '=' and a method body after '%.*s'", (int)n, sel);
    next(c);
    if (c->tok.type != TK_LPAREN)
        cerror(c, "expected '(' to start the method body");
    parse_method(c, sel, n, args, arglens, nargs, t.start);
    add_slot(c, m, sel, n, 0);
}

static void parse_object(Comp *c)
{
    if (paren_bar_is_method(c))
        cerror(c, "a method can only be written as the value of a slot");
    next(c); /* ( */
    next(c); /* | */
    MapTmpl *m = aalloc(c, sizeof *m);
    while (c->tok.type != TK_BAR) {
        if (m->n == MAX_SLOTS)
            cerror(c, "too many slots in one object literal");
        parse_slot(c, m);
        if (c->tok.type != TK_DOT)
            break;
        next(c);
    }
    expect(c, TK_BAR, "'.' between slots or '|' to close the slot list");
    expect(c, TK_RPAREN, "')' after '|'");

    Lit lit;
    memset(&lit, 0, sizeof lit);
    lit.kind = L_MAP;
    lit.map = m;
    int k = add_lit(c, lit);
    emit(c, OP_MAKE_OBJECT);
    emit(c, k);
    adjust(c, 1 - m->n);
}

static void push_lit(Comp *c, Lit lit)
{
    int k = add_lit(c, lit);
    emit(c, OP_PUSH_LIT);
    emit(c, k);
    adjust(c, 1);
}

static void parse_primary(Comp *c)
{
    Tok t = c->tok;
    const char *s = c->src + t.start;
    Lit lit;
    memset(&lit, 0, sizeof lit);

    switch (t.type) {
    case TK_IDENT: {
        int depth, i;
        next(c);
        if (word_is(s, t.len, "self")) {
            op(c, OP_PUSH_SELF, 1);
        } else if (word_is(s, t.len, "nil")) {
            op(c, OP_PUSH_NIL, 1);
        } else if (word_is(s, t.len, "true")) {
            op(c, OP_PUSH_TRUE, 1);
        } else if (word_is(s, t.len, "false")) {
            op(c, OP_PUSH_FALSE, 1);
        } else if ((i = resolve(c, s, t.len, &depth)) >= 0) {
            if (depth == 0) {
                emit(c, OP_PUSH_LOCAL);
            } else {
                emit(c, OP_PUSH_OUTER);
                emit(c, depth);
            }
            emit(c, i);
            adjust(c, 1);
        } else {
            /* Not a variable: a message to self. */
            op(c, OP_PUSH_SELF, 1);
            emit_send(c, s, t.len, 0);
        }
        return;
    }
    case TK_INT:
        next(c);
        if (t.ival >= -128 && t.ival <= 127) {
            emit(c, OP_PUSH_INT8);
            emit(c, (int)(t.ival & 0xFF));
            adjust(c, 1);
        } else {
            lit.kind = L_INT;
            lit.i = t.ival;
            push_lit(c, lit);
        }
        return;
    case TK_FLOAT:
        next(c);
        lit.kind = L_FLOAT;
        lit.f = t.fval;
        push_lit(c, lit);
        return;
    case TK_STRING:
        next(c);
        lit.kind = L_STRING;
        lit.s = t.sval;
        lit.slen = t.slen;
        push_lit(c, lit);
        return;
    case TK_SYMBOL:
        next(c);
        lit.kind = L_SYMBOL;
        lit.s = t.sval;
        lit.slen = t.slen;
        push_lit(c, lit);
        return;
    case TK_LPAREN:
        if (peek_type(c) == TK_BAR) {
            parse_object(c);
            return;
        }
        next(c);
        parse_expr(c);
        expect(c, TK_RPAREN, "')'");
        return;
    case TK_LBRACK:
        parse_block(c);
        return;
    case TK_LBRACE: {
        int n = 0;
        next(c);
        while (c->tok.type != TK_RBRACE) {
            if (n == 255)
                cerror(c, "too many elements in one array literal");
            parse_expr(c);
            n++;
            if (c->tok.type != TK_DOT)
                break;
            next(c);
        }
        expect(c, TK_RBRACE, "'.' between elements or '}' to close the array");
        emit(c, OP_MAKE_ARRAY);
        emit(c, n);
        adjust(c, 1 - n);
        return;
    }
    default:
        cerror(c, "expected an expression");
    }
}

static void parse_unary(Comp *c)
{
    parse_primary(c);
    while (c->tok.type == TK_IDENT) {
        Tok t = c->tok;
        next(c);
        emit_send(c, c->src + t.start, t.len, 0);
    }
}

static void parse_binary(Comp *c)
{
    parse_unary(c);
    while (c->tok.type == TK_BINOP) {
        Tok t = c->tok;
        next(c);
        parse_unary(c);
        emit_send(c, c->src + t.start, t.len, 1);
    }
}

static void parse_keyword(Comp *c)
{
    if (c->tok.type == TK_KEYWORD)
        op(c, OP_PUSH_SELF, 1); /* a keyword message to self */
    else
        parse_binary(c);
    if (c->tok.type == TK_KEYWORD) {
        char sel[256];
        size_t n = 0;
        int argc = 0;
        while (c->tok.type == TK_KEYWORD) {
            if (n + c->tok.len >= sizeof sel)
                cerror(c, "selector is too long");
            memcpy(sel + n, tok_text(c), c->tok.len);
            n += c->tok.len;
            next(c);
            parse_binary(c);
            argc++;
        }
        emit_send(c, sel, n, argc);
    }
}

static void parse_expr_inner(Comp *c);

/* Every nested construct comes back through here, so this is where the
 * parser's own recursion is bounded. */
static void parse_expr(Comp *c)
{
    if (++c->nesting > MAX_NESTING)
        cerror(c, "source is nested too deeply");
    parse_expr_inner(c);
    c->nesting--;
}

static void parse_expr_inner(Comp *c)
{
    if (c->tok.type == TK_IDENT && peek_type(c) == TK_ASSIGN) {
        Tok t = c->tok;
        const char *s = c->src + t.start;
        int depth, i;
        if (word_is(s, t.len, "self") || word_is(s, t.len, "nil") ||
            word_is(s, t.len, "true") || word_is(s, t.len, "false"))
            cerror(c, "cannot assign to '%.*s'", (int)t.len, s);
        next(c);
        next(c);
        parse_expr(c);
        if ((i = resolve(c, s, t.len, &depth)) >= 0) {
            if (depth == 0) {
                emit(c, OP_STORE_LOCAL);
            } else {
                emit(c, OP_STORE_OUTER);
                emit(c, depth);
            }
            emit(c, i);
        } else {
            /* Not a variable: assign to a slot reachable from self. */
            char setter[256];
            if (t.len + 2 > sizeof setter)
                cerror(c, "name is too long");
            memcpy(setter, s, t.len);
            setter[t.len] = ':';
            int ks = sym_lit(c, setter, t.len + 1);
            int kn = sym_lit(c, s, t.len);
            emit(c, OP_ASSIGN_SELF);
            emit(c, ks);
            emit(c, kn);
            emit(c, c->fn->is_toplevel);
            adjust(c, 1); /* the instruction needs one word of headroom */
            adjust(c, -1);
        }
        return;
    }
    parse_keyword(c);
}

/* Statements up to `terminator`; the value of the last one is returned. */
static void parse_body(Comp *c, int terminator, const char *what)
{
    Proto *p = c->fn;
    int count = 0, returned = 0;
    while (c->tok.type != terminator) {
        if (count++)
            op(c, OP_POP, -1);
        returned = 0;
        if (c->tok.type == TK_CARET) {
            next(c);
            parse_expr(c);
            op(c, p->is_block ? OP_NLR : OP_RETURN, 0);
            returned = 1;
        } else {
            parse_expr(c);
        }
        if (c->tok.type != TK_DOT)
            break;
        next(c);
    }
    if (c->tok.type != terminator)
        cerror(c, "expected '.' between statements or %s", what);
    if (count == 0) {
        if (p->is_block) {
            op(c, OP_PUSH_NIL, 1);
            op(c, OP_RETURN, 0);
        } else {
            op(c, OP_RETURN_SELF, 0);
        }
    } else if (!returned) {
        op(c, OP_RETURN, 0);
    }
}

/* ------------------------------------------------------------ materialise */

static Value materialise(Vat *v, Proto *p);

static Value materialise_map(Vat *v, MapTmpl *t)
{
    Obj *m = vat_alloc_values(v, T_MAP, (size_t)(1 + 3 * t->n));
    m->f[0] = MK_INT(t->n);
    for (int i = 0; i < t->n; i++)
        MAP_FLAGS(m, i) = MK_INT(t->flags[i]);
    PUSH(VAL(m));
    for (int i = 0; i < t->n; i++) {
        Value name = sym_intern(v, t->names[i], t->lens[i]);
        MAP_NAME(OBJ(ST(0)), i) = name;
        if (t->flags[i] & SLOT_ASSIGNABLE) {
            char *tmp = malloc(t->lens[i] + 2);
            if (!tmp)
                vat_fatal("out of memory");
            memcpy(tmp, t->names[i], t->lens[i]);
            tmp[t->lens[i]] = ':';
            Value setter = sym_intern(v, tmp, t->lens[i] + 1);
            free(tmp);
            MAP_SETTER(OBJ(ST(0)), i) = setter;
        }
    }
    Value result = ST(0);
    POPN(1);
    return result;
}

static Value lit_value(Vat *v, Lit *l)
{
    switch (l->kind) {
    case L_INT:
        return MK_INT(l->i);
    case L_FLOAT:
        return float_new(v, l->f);
    case L_STRING:
        return str_new(v, l->s, l->slen);
    case L_SYMBOL:
        return sym_intern(v, l->s, l->slen);
    case L_PROTO:
        return materialise(v, l->proto);
    default:
        return materialise_map(v, l->map);
    }
}

static Value materialise(Vat *v, Proto *p)
{
    PUSH(VAL(vat_alloc_values(v, T_ARRAY, (size_t)p->nlits)));
    for (int i = 0; i < p->nlits; i++) {
        Value x = lit_value(v, &p->lits[i]);
        OBJ(ST(0))->f[i] = x;
    }
    Obj *code = bytes_alloc(v, T_BYTES, (size_t)p->ncode);
    memcpy(bytes_ptr(code), p->code, (size_t)p->ncode);
    PUSH(VAL(code));
    PUSH(sym_intern(v, p->name, strlen(p->name)));
    PUSH(p->src ? str_new(v, p->src, p->srclen) : V_NIL);
    /* ST(0) source, ST(1) name, ST(2) code, ST(3) literals */
    Obj *m = vat_alloc_values(v, T_METHOD, M_SIZE);
    m->f[M_CODE] = ST(2);
    m->f[M_LITS] = ST(3);
    m->f[M_NARGS] = MK_INT(p->nargs);
    m->f[M_NTEMPS] = MK_INT(p->ntemps);
    m->f[M_MAXSTACK] = MK_INT(p->maxdepth + 1);
    m->f[M_NAME] = ST(1);
    m->f[M_FLAGS] = MK_INT(p->is_block ? METHOD_BLOCK : 0);
    m->f[M_SOURCE] = ST(0);
    POPN(4);
    return VAL(m);
}

/* ------------------------------------------------------------------ entry */

/*
 * Compile the next top-level statement of `src` starting at *pos. Returns 1
 * with the method in *out, 0 at end of input, or -1 with the vat's error set.
 */
int skep_compile(Vat *v, const char *src, size_t len, size_t *pos, Value *out)
{
    Comp *c = calloc(1, sizeof *c);
    if (!c)
        vat_fatal("out of memory");
    c->v = v;
    c->src = src;
    c->len = len;
    c->pos = *pos;

    if (setjmp(c->jb)) {
        arena_free(c);
        free(c);
        *pos = len;
        return -1;
    }

    next(c);
    if (c->tok.type == TK_EOF) {
        arena_free(c);
        free(c);
        *pos = len;
        return 0;
    }

    Proto *top = new_proto(c, NULL, 0);
    top->is_toplevel = 1;
    top->name = adup(c, "<top>", 5);
    c->fn = top;
    if (c->tok.type == TK_CARET)
        next(c);
    parse_expr(c);
    op(c, OP_RETURN, 0);
    if (c->tok.type == TK_DOT)
        *pos = c->pos;
    else if (c->tok.type == TK_EOF)
        *pos = len;
    else
        cerror(c, "expected '.' or the end of input after the statement");

    *out = materialise(v, top);
    arena_free(c);
    free(c);
    return 1;
}

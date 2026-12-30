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
 * This compiler exists to bootstrap: it compiles the kernel, and the few
 * statements with which the host starts something in the image. The
 * compiler that runs programs, the prompt and what agents are written is
 * the one in Skep (kernel/compiler.skep), which is this one again,
 * statement for statement, and is compiled by this one. Skep code reaches
 * this one only to measure the other against it (`_ParseMethods:`,
 * `_ParseSlots:`).
 *
 * Grammar (the syntax is a placeholder; see SPEC.md):
 *
 *   statement  = ["^"] expr
 *   expr       = IDENT ":=" expr | eventual
 *   eventual   = keyword { "<-" message }
 *   message    = IDENT | BINOP unary | KEYWORD binary { KEYWORD binary }
 *   keyword    = [binary] { KEYWORD binary } | [binary] "addSlot:" slot
 *   binary     = unary { BINOP unary }
 *   unary      = primary { IDENT }
 *   primary    = IDENT | literal | "(" expr ")" | object | block | array
 *              | literals
 *   object     = "(" "|" { slot "." } "|" ")"
 *   slot       = IDENT ["*"] [ "=" value | ":=" expr ]
 *              | BINOP IDENT "=" method
 *              | { KEYWORD IDENT } "=" method
 *   value      = method | declared | expr
 *   declared   = "?" STRING { "example:" binary } [ method ]
 *   method     = "(" [ "|" { IDENT } "|" ] { statement "." } ")"
 *   literals   = "#(" { element } ")"
 *   element    = INT | FLOAT | STRING | SYMBOL | IDENT | KEYWORD | BINOP
 *              | "#(" { element } ")" | "(" { element } ")"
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
    TK_COLON,
    TK_SEMI,
    TK_LITARRAY /* #( */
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
#define MAX_EXAMPLES 16
#define MAX_SLOTS 255
#define MAX_LITS 255
#define MAX_DEPTH 240
#define MAX_NESTING 200
#define MAX_INLINE 24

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
    int is_unwritten; /* declared with `?`: a description and no body */
    char *intent;
    size_t intentlen;
    Proto *examples[MAX_EXAMPLES]; /* what a declared method must satisfy */
    int nexamples;
    char *names[MAX_LOCALS];
    size_t name_lens[MAX_LOCALS];
    uint8_t inl[MAX_LOCALS]; /* nonzero: a local of an inlined block */
    /* For a debugger: the first name each place was given. Inlined blocks
     * that follow one another share places, so a later name is not kept. */
    char *seen[MAX_LOCALS];
    size_t seen_lens[MAX_LOCALS];
    int nargs, ntemps, maxtemps;
    int nsites; /* send sites, each with an inline cache */
    uint8_t *code;
    int ncode, capcode;
    Lit *lits;
    int nlits, caplits;
    int depth, maxdepth;
    char *name;
    char *src;
    size_t srclen;
    int protects;     /* calls _Protect: it catches errors (METHOD_PROTECTS) */
    int src_embedded; /* the text is in the embedded kernel, at src_off */
    size_t src_off;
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
    int runtime; /* compiling at run time: methods only, no primitives */
    Proto *tell_fn; /* where the last eventual send was compiled, and */
    int tell_end;   /* where its code ends (see discard) */
    /* The send compiled last, for a cascade that may follow it: the
     * function it is in, where its instruction is, and where its receiver
     * had just been pushed. send_at is -1 when there is none to cascade
     * from. */
    Proto *send_fn;
    int send_at, send_recv_at;
    int inline_depth;             /* inlining attempts in progress */
    uint8_t viol[MAX_INLINE + 1]; /* attempt must be abandoned */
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
    if (ch == '#' && peekch(c, 1) == '(') {
        c->pos += 2;
        t->type = TK_LITARRAY;
        t->len = 2;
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
    case ';':
        t->type = TK_SEMI;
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

/* Remember a method's text. What is compiled from the embedded kernel is
 * not copied: the method will refer to it where it lies in the binary. */
static void set_source(Comp *c, Proto *m, size_t start, size_t len)
{
    m->srclen = len;
    if (c->src == skep_kernel && start < SOURCE_REF_LIMIT &&
        len < SOURCE_REF_LIMIT) {
        m->src_embedded = 1;
        m->src_off = start;
    } else {
        m->src = adup(c, c->src + start, len);
    }
}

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
        if (c->runtime)
            cerror(c, "'%.*s': primitives cannot be used in code compiled "
                      "at run time", (int)n, sel);
        int p = prim_find(sel, n, argc);
        if (p < 0)
            cerror(c, "unknown primitive '%.*s'", (int)n, sel);
        emit(c, OP_PRIM);
        emit(c, p);
        c->send_at = -1;
        if (n == 8 && memcmp(sel, "_Protect", 8) == 0)
            c->fn->protects = 1;
    } else {
        Proto *p = c->fn;
        c->send_fn = p;
        c->send_at = p->ncode;
        c->send_recv_at = p->ncode; /* right for a send with no arguments */
        emit(c, OP_SEND);
        emit(c, sym_lit(c, sel, n));
        emit(c, argc);
        emit(c, p->nsites < IC_NO_SITE ? p->nsites++ : IC_NO_SITE);
        adjust(c, -argc);
        return;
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
    p->inl[count] = 0;
    if (!p->seen[count]) {
        p->seen[count] = p->names[count];
        p->seen_lens[count] = n;
    }
    if (is_arg)
        p->nargs++;
    else
        p->ntemps++;
    if (p->ntemps > p->maxtemps)
        p->maxtemps = p->ntemps;
}

/*
 * A temporary of the enclosing function that stands in for a parameter or
 * temporary of an inlined block (or, with no name, for a loop's hidden
 * counter). It may shadow an outer name. Returns its index.
 */
static int add_inline_local(Comp *c, const char *s, size_t n)
{
    Proto *p = c->fn;
    int count = p->nargs + p->ntemps;
    if (count == MAX_LOCALS)
        cerror(c, "too many arguments and temporaries (the limit is %d)",
               MAX_LOCALS);
    p->names[count] = adup(c, s, n);
    p->name_lens[count] = n;
    p->inl[count] = n ? (uint8_t)c->inline_depth : 0;
    if (!p->seen[count] && n) {
        p->seen[count] = p->names[count];
        p->seen_lens[count] = n;
    }
    p->ntemps++;
    if (p->ntemps > p->maxtemps)
        p->maxtemps = p->ntemps;
    return count;
}

/* Find a variable in this function or, for blocks, the enclosing ones. */
static int resolve(Comp *c, const char *s, size_t n, int *depth)
{
    int d = 0;
    for (Proto *p = c->fn; p; p = p->parent, d++) {
        for (int i = p->nargs + p->ntemps - 1; i >= 0; i--)
            if (p->name_lens[i] == n && memcmp(p->names[i], s, n) == 0) {
                /* A real block is capturing a variable of an inlined
                 * block. Each activation of a real block gets fresh
                 * variables and an inlined one does not, so that
                 * inlining attempt has to be abandoned. */
                if (d > 0 && p->inl[i])
                    c->viol[p->inl[i] - 1] = 1;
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

/* The brackets, for looking past them. "#(" is one token, and its end is a
 * ")" like any other. */
static int opens(int t)
{
    return t == TK_LPAREN || t == TK_LBRACK || t == TK_LBRACE ||
           t == TK_LITARRAY;
}

static int closes(int t)
{
    return t == TK_RPAREN || t == TK_RBRACK || t == TK_RBRACE;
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
        if (opens(t)) {
            depth++;
        } else if (closes(t)) {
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
    set_source(c, m, slot_start, end - slot_start);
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

static void parse_binary(Comp *c);

/*
 * `selector = ? 'what it should do'` declares a method without writing it.
 * The slot holds a method with no body; sending to it asks the receiver's
 * `unwritten:with:` to supply one (see trap in interp.c).
 *
 * The description may be followed by examples, each an expression that
 * must answer true once the method exists:
 *
 *     double: n = ? 'Twice n' example: (double: 3) = 6
 *
 * An example is compiled as a method of no arguments, to be run with the
 * object that holds the declaration as self.
 *
 * A body may follow all that:
 *
 *     double: n = ? 'Twice n' example: (double: 3) = 6 ( n * 2 )
 *
 * Then the method is written, and is an ordinary method that says why
 * it is there and what must be true of it.
 */
static void parse_unwritten(Comp *c, const char *sel, size_t n, char **args,
                            size_t *arglens, int nargs, size_t slot_start)
{
    next(c); /* ? */
    if (c->tok.type != TK_STRING)
        cerror(c, "expected a description in quotes after '?'");
    Proto *outer = c->fn;
    Proto *m = new_proto(c, NULL, 0);
    m->name = adup(c, sel, n);
    m->intent = c->tok.sval;
    m->intentlen = c->tok.slen;
    c->fn = m;
    for (int i = 0; i < nargs; i++)
        add_local(c, args[i], arglens[i], 1);
    size_t end = c->tok.start + c->tok.len;
    next(c);
    while (c->tok.type == TK_KEYWORD &&
           word_is(tok_text(c), c->tok.len, "example:")) {
        if (m->nexamples == MAX_EXAMPLES)
            cerror(c, "a declared method can have at most %d examples",
                   MAX_EXAMPLES);
        next(c);
        size_t from = c->tok.start;
        Proto *ex = new_proto(c, NULL, 0);
        ex->name = adup(c, "example", 7);
        c->fn = ex;
        parse_binary(c);
        op(c, OP_RETURN, 0);
        end = c->tok.start;
        while (end > from && isspace((unsigned char)c->src[end - 1]))
            end--;
        ex->src = adup(c, c->src + from, end - from);
        ex->srclen = end - from;
        m->examples[m->nexamples++] = ex;
    }
    c->fn = m;
    if (c->tok.type == TK_LPAREN) {
        /* Written, with its reason: the body, as parse_method reads one. */
        next(c);
        if (c->tok.type == TK_BAR)
            parse_temps(c);
        parse_body(c, TK_RPAREN, "')' to close the method");
        end = c->tok.start + 1;
        next(c);
    } else {
        /* A keyword here is a slip for example:, or an example put in the
         * wrong place: nothing that may follow a declaration begins so. */
        if (c->tok.type == TK_KEYWORD)
            cerror(c, "after a description comes example: with an expression, "
                      "or the body in parentheses, not '%.*s'",
                   (int)c->tok.len, tok_text(c));
        if (c->runtime)
            cerror(c, "code compiled at run time must define its methods "
                      "in full");
        m->is_unwritten = 1;
        op(c, OP_RETURN_SELF, 0);
    }
    set_source(c, m, slot_start, end - slot_start);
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
        int is_method = 0;
        if (c->tok.type == TK_ASSIGN) {
            next(c);
            parse_expr(c);
            flags |= SLOT_ASSIGNABLE;
        } else if (tok_is_binop(c, "=")) {
            next(c);
            if (tok_is_binop(c, "?")) {
                parse_unwritten(c, s, t.len, NULL, NULL, 0, t.start);
                is_method = 1;
            } else if (c->tok.type == TK_LPAREN &&
                       (peek_type(c) != TK_BAR || paren_bar_is_method(c))) {
                parse_method(c, s, t.len, NULL, NULL, 0, t.start);
                is_method = 1;
            } else {
                parse_expr(c);
            }
        } else {
            op(c, OP_PUSH_NIL, 1);
            flags |= SLOT_ASSIGNABLE;
        }
        if (c->runtime && (!is_method || flags))
            cerror(c, "'%.*s': code compiled at run time can only define "
                      "methods", (int)t.len, s);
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
        if (c->runtime)
            cerror(c, "a method must start with its name and parameters, "
                      "as in 'name: x = ( ... )'");
        cerror(c, "expected a slot definition");
    }
    if (!tok_is_binop(c, "="))
        cerror(c, "expected '=' and a method body after '%.*s'", (int)n, sel);
    next(c);
    if (tok_is_binop(c, "?")) {
        parse_unwritten(c, sel, n, args, arglens, nargs, t.start);
        add_slot(c, m, sel, n, 0);
        return;
    }
    if (c->tok.type != TK_LPAREN)
        cerror(c, "expected '(' to start the method body, or '?' and a "
                  "description");
    parse_method(c, sel, n, args, arglens, nargs, t.start);
    add_slot(c, m, sel, n, 0);
}

/* The slot values are on the stack: make the object that holds them. */
static void make_object(Comp *c, MapTmpl *m)
{
    Lit lit;
    memset(&lit, 0, sizeof lit);
    lit.kind = L_MAP;
    lit.map = m;
    int k = add_lit(c, lit);
    emit(c, OP_MAKE_OBJECT);
    emit(c, k);
    adjust(c, 1 - m->n);
}

static void parse_object(Comp *c)
{
    if (paren_bar_is_method(c))
        cerror(c, "a method body must come straight after a slot's name "
                  "and '=', as in 'name = ( ... )' or 'name: x = ( ... )'");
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
    if (c->tok.type == TK_KEYWORD &&
        word_is(tok_text(c), c->tok.len, "example:"))
        cerror(c, "example: comes before the body of a method, after its "
                  "description: name = ? 'why' example: expression ( body )");
    expect(c, TK_BAR, "'.' between slots or '|' to close the slot list");
    expect(c, TK_RPAREN, "')' after '|'");
    make_object(c, m);
}

/*
 * A definition: `target addSlot: slot`, where the slot is written as it
 * would be inside an object, not as an expression. The target has been
 * compiled. It means `target addSlots: (| slot |)` and compiles to exactly
 * that, so it is a message like any other: it needs no more authority than
 * holding the target, and an object can answer `addSlots:` in its own way.
 */
static void parse_define(Comp *c)
{
    next(c); /* addSlot: */
    if (c->tok.type != TK_IDENT && c->tok.type != TK_KEYWORD &&
        (c->tok.type != TK_BINOP || tok_is_binop(c, "<-")))
        cerror(c, "expected a slot after 'addSlot:', as in "
                  "'target addSlot: name = ( ... )'");
    MapTmpl *m = aalloc(c, sizeof *m);
    parse_slot(c, m);
    make_object(c, m);
    emit_send(c, "addSlots:", 9, 1);
}

static void push_lit(Comp *c, Lit lit)
{
    int k = add_lit(c, lit);
    emit(c, OP_PUSH_LIT);
    emit(c, k);
    adjust(c, 1);
}

static void parse_primary(Comp *c);

/*
 * A literal array, as in Smalltalk: `#(1 2.5 'three' #four five (6 7))`.
 * Elements are written without separators and are not expressions. A bare
 * name or operator is a symbol, except true, false and nil; parentheses
 * nest, with or without the #. Unlike the brace form, nothing here is
 * evaluated.
 *
 * It compiles to the same code as `{1. 2.5. 'three'}`, so each evaluation
 * answers a new array. In Smalltalk the array is made once and shared by
 * every evaluation, which lets one caller's change show up in another's;
 * that sharing can come back when arrays can be frozen.
 */
static void parse_literal_array(Comp *c)
{
    int n = 0;
    next(c); /* #( or ( */
    while (c->tok.type != TK_RPAREN) {
        Tok t = c->tok;
        Lit lit;
        memset(&lit, 0, sizeof lit);
        if (n == 255)
            cerror(c, "too many elements in one array literal");
        switch (t.type) {
        case TK_EOF:
            cerror(c, "expected ')' to close the array that starts with '#('");
            break;
        case TK_INT:
        case TK_FLOAT:
        case TK_STRING:
        case TK_SYMBOL:
            parse_primary(c);
            break;
        case TK_LITARRAY:
        case TK_LPAREN:
            parse_literal_array(c);
            break;
        case TK_IDENT:
            next(c);
            if (word_is(c->src + t.start, t.len, "nil")) {
                op(c, OP_PUSH_NIL, 1);
            } else if (word_is(c->src + t.start, t.len, "true")) {
                op(c, OP_PUSH_TRUE, 1);
            } else if (word_is(c->src + t.start, t.len, "false")) {
                op(c, OP_PUSH_FALSE, 1);
            } else {
                lit.kind = L_SYMBOL;
                lit.s = adup(c, c->src + t.start, t.len);
                lit.slen = t.len;
                push_lit(c, lit);
            }
            break;
        case TK_KEYWORD: {
            /* at:put: is one symbol when written without a gap. */
            size_t end = t.start + t.len;
            next(c);
            while (c->tok.type == TK_KEYWORD && c->tok.start == end) {
                end += c->tok.len;
                next(c);
            }
            lit.kind = L_SYMBOL;
            lit.s = adup(c, c->src + t.start, end - t.start);
            lit.slen = end - t.start;
            push_lit(c, lit);
            break;
        }
        case TK_BINOP:
            /* A minus sign right before a number makes it negative here,
             * where there is no subtraction it could mean instead. */
            if (t.len == 1 && c->src[t.start] == '-' &&
                isdigit((unsigned char)peekch(c, 0)) &&
                c->pos == t.start + 1) {
                c->pos = t.start;
                c->tok.type = TK_EOF; /* read the sign as part of the number */
                next(c);
                parse_primary(c);
                break;
            }
            next(c);
            lit.kind = L_SYMBOL;
            lit.s = adup(c, c->src + t.start, t.len);
            lit.slen = t.len;
            push_lit(c, lit);
            break;
        default:
            cerror(c, "only numbers, strings, symbols, true, false, nil and "
                      "nested arrays can appear in '#( )'");
        }
        n++;
    }
    next(c); /* ) */
    emit(c, OP_MAKE_ARRAY);
    emit(c, n);
    adjust(c, 1 - n);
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
            return; /* a cascade may follow it */
        }
        c->send_at = -1;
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
        c->send_at = -1; /* '(a foo); bar' is not a cascade to a */
        return;
    case TK_LBRACK:
        parse_block(c);
        return;
    case TK_LITARRAY:
        parse_literal_array(c);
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
        /* "| a b |" after a statement: temporaries written too late. */
        if (t.type == TK_BAR &&
            (peek_type(c) == TK_IDENT || peek_type(c) == TK_BAR))
            cerror(c, "temporaries must be declared at the start of the "
                      "method or block, before its first statement");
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
    while (c->tok.type == TK_BINOP && !tok_is_binop(c, "<-")) {
        Tok t = c->tok;
        int recv_at = c->fn->ncode;
        next(c);
        parse_unary(c);
        emit_send(c, c->src + t.start, t.len, 1);
        c->send_recv_at = recv_at;
    }
}

/* ------------------------------------------------- inlined control flow */

/*
 * ifTrue:, ifFalse:, and:, or:, whileTrue:, whileFalse:, to:do: and
 * timesRepeat: are compiled to jumps when their block arguments are written
 * out as literals. The blocks' code goes straight into the enclosing
 * function and no block object is created.
 *
 * Two things keep this invisible. A receiver that is not true or false is
 * an error where a real send would have looked up the message. And if a
 * real block inside an inlined one captures one of its variables, or a
 * block has the wrong number of parameters, the attempt is undone and the
 * message is compiled as an ordinary send.
 */

typedef struct Checkpoint {
    size_t pos;
    Tok tok;
    int ncode, nlits, nsites, depth, ntemps, nesting;
    uint64_t seen; /* which places had a name for the debugger */
} Checkpoint;

static void inline_begin(Comp *c, Checkpoint *cp)
{
    Proto *p = c->fn;
    cp->pos = c->pos;
    cp->tok = c->tok;
    cp->ncode = p->ncode;
    cp->nlits = p->nlits;
    cp->nsites = p->nsites;
    cp->depth = p->depth;
    cp->ntemps = p->ntemps;
    cp->nesting = c->nesting;
    cp->seen = 0;
    for (int i = 0; i < MAX_LOCALS; i++)
        if (p->seen[i])
            cp->seen |= (uint64_t)1 << i;
    c->viol[c->inline_depth++] = 0;
}

/* Returns 1 if the inlined code stands, 0 if it was undone. */
static int inline_end(Comp *c, Checkpoint *cp)
{
    Proto *p = c->fn;
    p->ntemps = cp->ntemps;
    if (!c->viol[--c->inline_depth])
        return 1;
    c->tell_fn = NULL; /* the code it pointed into is being taken back */
    for (int i = 0; i < MAX_LOCALS; i++)
        if (!(cp->seen >> i & 1))
            p->seen[i] = NULL;
    c->pos = cp->pos;
    c->tok = cp->tok;
    p->ncode = cp->ncode;
    p->nlits = cp->nlits;
    p->nsites = cp->nsites;
    p->depth = cp->depth;
    c->nesting = cp->nesting;
    return 0;
}

static int emit_jump(Comp *c, int opcode)
{
    emit(c, opcode);
    emit(c, 0);
    emit(c, 0);
    return c->fn->ncode;
}

static void patch_jump(Comp *c, int after)
{
    int offset = c->fn->ncode - after;
    if (offset > 0xFFFF)
        cerror(c, "block is too long to inline");
    c->fn->code[after - 2] = (uint8_t)(offset >> 8);
    c->fn->code[after - 1] = (uint8_t)(offset & 0xFF);
}

static void emit_jump_back(Comp *c, int target)
{
    int offset = c->fn->ncode + 3 - target;
    if (offset > 0xFFFF)
        cerror(c, "loop body is too long");
    emit(c, OP_JUMP_BACK);
    emit(c, offset >> 8);
    emit(c, offset & 0xFF);
}

static void emit_local(Comp *c, int opcode, int index)
{
    emit(c, opcode);
    emit(c, index);
    if (opcode == OP_PUSH_LOCAL)
        adjust(c, 1);
}

static int kw_is(Comp *c, const char *w)
{
    return c->tok.type == TK_KEYWORD && word_is(tok_text(c), c->tok.len, w);
}

/* With "[" as the current token, move past the matching "]". */
static int skip_block(Comp *c)
{
    int depth = 0;
    for (;;) {
        int t = c->tok.type;
        if (t == TK_EOF)
            return 0;
        if (opens(t))
            depth++;
        else if (closes(t) && --depth == 0) {
            next(c);
            return 1;
        }
        next(c);
    }
}

/* Is the current token a literal block that is the whole argument? */
static int skip_block_arg(Comp *c)
{
    if (c->tok.type != TK_LBRACK || !skip_block(c))
        return 0;
    return c->tok.type != TK_IDENT && c->tok.type != TK_BINOP;
}

enum {
    INL_NONE,
    INL_IF_TRUE,
    INL_IF_FALSE,
    INL_AND,
    INL_OR,
    INL_TIMES,
    INL_IF_TRUE_FALSE,
    INL_IF_FALSE_TRUE
};

/* The current token is a keyword: does an inlinable message start here? */
static int inline_pattern(Comp *c)
{
    size_t pos = c->pos;
    Tok save = c->tok;
    int pat = INL_NONE;
    int first = kw_is(c, "ifTrue:")        ? INL_IF_TRUE
                : kw_is(c, "ifFalse:")     ? INL_IF_FALSE
                : kw_is(c, "and:")         ? INL_AND
                : kw_is(c, "or:")          ? INL_OR
                : kw_is(c, "timesRepeat:") ? INL_TIMES
                                           : INL_NONE;
    if (first) {
        next(c);
        if (skip_block_arg(c)) {
            if (c->tok.type != TK_KEYWORD) {
                pat = first;
            } else if (first <= INL_IF_FALSE &&
                       kw_is(c, first == INL_IF_TRUE ? "ifFalse:" : "ifTrue:")) {
                next(c);
                if (skip_block_arg(c) && c->tok.type != TK_KEYWORD)
                    pat = first == INL_IF_TRUE ? INL_IF_TRUE_FALSE
                                               : INL_IF_FALSE_TRUE;
            }
        }
    }
    c->tok = save;
    c->pos = pos;
    return pat;
}

/* "[" is current: 1 for [..] whileTrue: [..], 2 for whileFalse:, else 0. */
static int while_pattern(Comp *c)
{
    size_t pos = c->pos;
    Tok save = c->tok;
    int pat = 0;
    if (skip_block(c)) {
        int which = kw_is(c, "whileTrue:") ? 1 : kw_is(c, "whileFalse:") ? 2 : 0;
        if (which) {
            next(c);
            if (skip_block_arg(c) && c->tok.type != TK_KEYWORD)
                pat = which;
        }
    }
    c->tok = save;
    c->pos = pos;
    return pat;
}

/* "do:" is current, after "to: limit": is its argument a literal block? */
static int do_pattern(Comp *c)
{
    size_t pos = c->pos;
    Tok save = c->tok;
    next(c);
    int ok = skip_block_arg(c) && c->tok.type != TK_KEYWORD;
    c->tok = save;
    c->pos = pos;
    return ok;
}

/* Consume "[", parameters and temporaries of a block being inlined. */
static void inline_open(Comp *c, int want_params, int *first, int *first_temp,
                        int *ntemps)
{
    Proto *p = c->fn;
    int nparams = 0;
    next(c); /* [ */
    *first = p->nargs + p->ntemps;
    while (c->tok.type == TK_COLON) {
        next(c);
        if (c->tok.type != TK_IDENT)
            cerror(c, "expected a parameter name after ':'");
        add_inline_local(c, tok_text(c), c->tok.len);
        nparams++;
        next(c);
    }
    if (nparams > 0 && c->tok.type != TK_RBRACK)
        expect(c, TK_BAR, "'|' after the block parameters");
    if (nparams != want_params)
        c->viol[c->inline_depth - 1] = 1; /* let the real send complain */
    *first_temp = p->nargs + p->ntemps;
    *ntemps = 0;
    if (c->tok.type == TK_BAR) {
        next(c);
        while (c->tok.type == TK_IDENT) {
            add_inline_local(c, tok_text(c), c->tok.len);
            (*ntemps)++;
            next(c);
            if (c->tok.type == TK_DOT)
                next(c);
        }
        expect(c, TK_BAR, "'|' to close the temporaries");
    }
}

/*
 * Drop the value of the statement just compiled. If that statement was an
 * eventual send, nobody can ever see its promise, so the send is changed to
 * the form that makes none: one message instead of a message and a reply.
 */
static void discard(Comp *c)
{
    Proto *p = c->fn;
    int send = prim_find("_EventualSend:With:", 19, 2);
    if (c->tell_fn == p && c->tell_end == p->ncode && p->ncode >= 3 &&
        p->code[p->ncode - 3] == OP_PRIM && p->code[p->ncode - 2] == send)
        p->code[p->ncode - 2] =
            (uint8_t)prim_find("_EventualTell:With:", 19, 2);
    op(c, OP_POP, -1);
}

/* The statements of a block being inlined, through "]". Leaves the block's
 * value on the stack and takes its variables out of scope. */
static void inline_body(Comp *c, int first, int first_temp, int ntemps)
{
    Proto *p = c->fn;
    int count = 0;
    for (int i = 0; i < ntemps; i++) {
        op(c, OP_PUSH_NIL, 1); /* temporaries start out nil every time */
        emit_local(c, OP_STORE_LOCAL, first_temp + i);
        op(c, OP_POP, -1);
    }
    while (c->tok.type != TK_RBRACK) {
        if (count++)
            discard(c);
        if (c->tok.type == TK_CARET) {
            next(c);
            parse_expr(c);
            op(c, p->is_block ? OP_NLR : OP_RETURN, 0);
        } else {
            parse_expr(c);
        }
        if (c->tok.type != TK_DOT)
            break;
        next(c);
    }
    if (c->tok.type != TK_RBRACK)
        cerror(c, "expected '.' between statements or ']' to close the block");
    if (count == 0)
        op(c, OP_PUSH_NIL, 1);
    next(c); /* ] */
    p->ntemps = first - p->nargs;
}

static void inline_block(Comp *c)
{
    int first, first_temp, ntemps;
    inline_open(c, 0, &first, &first_temp, &ntemps);
    inline_body(c, first, first_temp, ntemps);
}

/* The receiver is on the stack and the current token is the keyword. */
static int try_inline_cond(Comp *c, int pat)
{
    Checkpoint cp;
    Proto *p = c->fn;
    int depth = p->depth, a, b;
    inline_begin(c, &cp);
    next(c);
    if (pat == INL_TIMES) {
        int limit = add_inline_local(c, "", 0);
        int count = add_inline_local(c, "", 0);
        emit_local(c, OP_STORE_LOCAL, limit); /* the receiver stays as value */
        emit(c, OP_PUSH_INT8);
        emit(c, 0);
        adjust(c, 1);
        emit_local(c, OP_STORE_LOCAL, count);
        op(c, OP_POP, -1);
        int top = p->ncode;
        emit_local(c, OP_PUSH_LOCAL, count);
        emit_local(c, OP_PUSH_LOCAL, limit);
        emit_send(c, "<", 1, 1);
        a = emit_jump(c, OP_JUMP_IF_FALSE);
        adjust(c, -1);
        inline_block(c);
        discard(c);
        emit_local(c, OP_PUSH_LOCAL, count);
        emit(c, OP_PUSH_INT8);
        emit(c, 1);
        adjust(c, 1);
        emit_send(c, "+", 1, 1);
        emit_local(c, OP_STORE_LOCAL, count);
        op(c, OP_POP, -1);
        emit_jump_back(c, top);
        patch_jump(c, a);
        return inline_end(c, &cp);
    }
    int jump_if_false = pat == INL_IF_TRUE || pat == INL_AND ||
                        pat == INL_IF_TRUE_FALSE;
    a = emit_jump(c, jump_if_false ? OP_JUMP_IF_FALSE : OP_JUMP_IF_TRUE);
    adjust(c, -1);
    inline_block(c);
    b = emit_jump(c, OP_JUMP);
    patch_jump(c, a);
    p->depth = depth - 1;
    if (pat == INL_IF_TRUE_FALSE || pat == INL_IF_FALSE_TRUE) {
        next(c); /* the second keyword */
        inline_block(c);
    } else {
        op(c, pat == INL_AND ? OP_PUSH_FALSE
              : pat == INL_OR ? OP_PUSH_TRUE
                              : OP_PUSH_NIL,
           1);
    }
    patch_jump(c, b);
    return inline_end(c, &cp);
}

/* The current token is the "[" of the condition block. */
static int try_inline_while(Comp *c, int which)
{
    Checkpoint cp;
    Proto *p = c->fn;
    inline_begin(c, &cp);
    int top = p->ncode;
    inline_block(c);
    next(c); /* whileTrue: or whileFalse: */
    int a = emit_jump(c, which == 1 ? OP_JUMP_IF_FALSE : OP_JUMP_IF_TRUE);
    adjust(c, -1);
    inline_block(c);
    discard(c);
    emit_jump_back(c, top);
    patch_jump(c, a);
    op(c, OP_PUSH_NIL, 1);
    return inline_end(c, &cp);
}

/* Start and limit are on the stack and the current token is "do:". */
static int try_inline_to_do(Comp *c)
{
    Checkpoint cp;
    Proto *p = c->fn;
    int first, first_temp, ntemps;
    inline_begin(c, &cp);
    next(c);
    int limit = add_inline_local(c, "", 0);
    int count = add_inline_local(c, "", 0);
    emit_local(c, OP_STORE_LOCAL, limit);
    op(c, OP_POP, -1);
    emit_local(c, OP_STORE_LOCAL, count); /* the start stays as the value */
    inline_open(c, 1, &first, &first_temp, &ntemps);
    int top = p->ncode;
    emit_local(c, OP_PUSH_LOCAL, count);
    emit_local(c, OP_PUSH_LOCAL, limit);
    emit_send(c, "<=", 2, 1);
    int a = emit_jump(c, OP_JUMP_IF_FALSE);
    adjust(c, -1);
    /* The block's parameter is a copy, as it would be for a real block. */
    emit_local(c, OP_PUSH_LOCAL, count);
    emit_local(c, OP_STORE_LOCAL, first);
    op(c, OP_POP, -1);
    inline_body(c, first, first_temp, ntemps);
    discard(c);
    emit_local(c, OP_PUSH_LOCAL, count);
    emit(c, OP_PUSH_INT8);
    emit(c, 1);
    adjust(c, 1);
    emit_send(c, "+", 1, 1);
    emit_local(c, OP_STORE_LOCAL, count);
    op(c, OP_POP, -1);
    emit_jump_back(c, top);
    patch_jump(c, a);
    return inline_end(c, &cp);
}

static void parse_keyword(Comp *c)
{
    int can_inline = c->inline_depth < MAX_INLINE;
    if (c->tok.type == TK_LBRACK && can_inline) {
        int which = while_pattern(c);
        if (which && try_inline_while(c, which))
            return;
    }
    if (c->tok.type == TK_KEYWORD)
        op(c, OP_PUSH_SELF, 1); /* a keyword message to self */
    else
        parse_binary(c);
    if (c->tok.type != TK_KEYWORD)
        return;
    if (kw_is(c, "addSlot:")) {
        parse_define(c);
        return;
    }
    if (can_inline) {
        int pat = inline_pattern(c);
        if (pat && try_inline_cond(c, pat))
            return;
    }

    char sel[256];
    size_t n = 0;
    int argc = 0;
    int recv_at = c->fn->ncode;
    while (c->tok.type == TK_KEYWORD) {
        int is_to = argc == 0 && kw_is(c, "to:");
        if (n + c->tok.len >= sizeof sel)
            cerror(c, "selector is too long");
        memcpy(sel + n, tok_text(c), c->tok.len);
        n += c->tok.len;
        next(c);
        parse_binary(c);
        argc++;
        if (is_to && can_inline && kw_is(c, "do:") && do_pattern(c) &&
            try_inline_to_do(c))
            return;
    }
    emit_send(c, sel, n, argc);
    c->send_recv_at = recv_at;
}

/*
 * A cascade: `a foo; bar: 1; baz` sends each message to the receiver of
 * the first one, and its value is what the last answers. The first send
 * has been compiled. Its receiver is kept in a hidden temporary, by a
 * store put in where the receiver had just been pushed, and pushed again
 * for each message that follows.
 */
static void parse_cascade(Comp *c)
{
    Proto *p = c->fn;
    if (c->send_fn != p || c->send_at < 0 || c->send_at + 4 != p->ncode)
        cerror(c, "';' must come after a message: 'a foo; bar' sends both "
                  "to a");
    int at = c->send_recv_at;
    /* A slot nothing has used: code between the receiver and here may have
     * had hidden temporaries of its own, since given back. Their names go,
     * so that nothing resolves to them while the count is raised. */
    int scope = p->ntemps;
    for (int i = p->nargs + scope; i < p->nargs + p->maxtemps; i++)
        p->name_lens[i] = 0;
    p->ntemps = p->maxtemps;
    int slot = add_inline_local(c, "", 0);
    emit(c, 0);
    emit(c, 0);
    memmove(p->code + at + 2, p->code + at, (size_t)(p->ncode - 2 - at));
    p->code[at] = OP_STORE_LOCAL;
    p->code[at + 1] = (uint8_t)slot;

    while (c->tok.type == TK_SEMI) {
        char sel[256];
        size_t n = 0;
        int argc = 0;
        next(c);
        op(c, OP_POP, -1);
        emit(c, OP_PUSH_LOCAL);
        emit(c, slot);
        adjust(c, 1);
        if (c->tok.type == TK_IDENT) {
            n = c->tok.len;
            if (n >= sizeof sel)
                cerror(c, "selector is too long");
            memcpy(sel, tok_text(c), n);
            next(c);
        } else if (c->tok.type == TK_BINOP && !tok_is_binop(c, "<-")) {
            n = c->tok.len;
            if (n >= sizeof sel)
                cerror(c, "selector is too long");
            memcpy(sel, tok_text(c), n);
            next(c);
            parse_unary(c);
            argc = 1;
        } else if (c->tok.type == TK_KEYWORD) {
            if (kw_is(c, "addSlot:"))
                cerror(c, "addSlot: cannot be part of a cascade");
            while (c->tok.type == TK_KEYWORD) {
                if (n + c->tok.len >= sizeof sel)
                    cerror(c, "selector is too long");
                memcpy(sel + n, tok_text(c), c->tok.len);
                n += c->tok.len;
                next(c);
                parse_binary(c);
                argc++;
            }
        } else {
            cerror(c, "expected a message after ';'");
        }
        emit_send(c, sel, n, argc);
    }
    p->ntemps = scope;
    c->send_at = -1;
}

/*
 * An eventual send: `receiver <- message`. The receiver has been compiled.
 * The message is put on the receiver's vat's queue and the expression's
 * value is a promise for the answer. It compiles to the selector, an array
 * of the arguments, and the primitive that does the queueing; it is part of
 * the language, so code compiled at run time may use it.
 */
static void parse_eventual(Comp *c)
{
    char sel[256];
    size_t n = 0;
    int argc = 0;
    next(c); /* <- */
    emit(c, OP_PUSH_LIT);
    int at = c->fn->ncode; /* the selector is known only after the arguments */
    emit(c, 0);
    adjust(c, 1);
    if (c->tok.type == TK_IDENT) {
        n = c->tok.len;
        if (n >= sizeof sel)
            cerror(c, "selector is too long");
        memcpy(sel, tok_text(c), n);
        next(c);
    } else if (c->tok.type == TK_BINOP && !tok_is_binop(c, "<-")) {
        n = c->tok.len;
        if (n >= sizeof sel)
            cerror(c, "selector is too long");
        memcpy(sel, tok_text(c), n);
        next(c);
        parse_unary(c);
        argc = 1;
    } else if (c->tok.type == TK_KEYWORD) {
        while (c->tok.type == TK_KEYWORD) {
            if (n + c->tok.len >= sizeof sel)
                cerror(c, "selector is too long");
            memcpy(sel + n, tok_text(c), c->tok.len);
            n += c->tok.len;
            next(c);
            parse_binary(c);
            argc++;
        }
    } else {
        cerror(c, "expected a message after '<-'");
    }
    if (sel[0] == '_')
        cerror(c, "'%.*s': a primitive cannot be sent with '<-'", (int)n, sel);
    c->fn->code[at] = (uint8_t)sym_lit(c, sel, n);
    emit(c, OP_MAKE_ARRAY);
    emit(c, argc);
    adjust(c, 1 - argc);
    emit(c, OP_PRIM);
    emit(c, prim_find("_EventualSend:With:", 19, 2));
    emit(c, 2);
    adjust(c, -2);
    c->tell_fn = c->fn;
    c->tell_end = c->fn->ncode;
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
    if (c->tok.type == TK_SEMI)
        parse_cascade(c);
    while (tok_is_binop(c, "<-"))
        parse_eventual(c);
}

/*
 * Statements up to `terminator`, and what the body answers.
 *
 * A block answers its last statement, and nil if it has none.
 *
 * A method answers what it says it answers and nothing else, because across
 * vats what a method answers is handed to the caller, and that should not
 * happen by accident:
 *
 *   ^ expr anywhere                  answers expr
 *   a body that is one expression    answers it:  double = ( n * 2 )
 *   anything else                    answers nil
 *
 * "Anything else" is a body of several statements whose last has no ^, an
 * empty body, and a body that is one assignment or one eventual send.
 * Those two read as things done, not as values: `clear = ( items := { } )`
 * does not hand out the array, and `notify = ( listener <- changed )` is a
 * tell, with no promise, where `^ listener <- changed` answers the promise.
 */
static void parse_body(Comp *c, int terminator, const char *what)
{
    Proto *p = c->fn;
    int count = 0, returned = 0, assigns = 0;
    while (c->tok.type != terminator) {
        if (count++)
            discard(c);
        returned = 0;
        assigns = 0;
        if (c->tok.type == TK_CARET) {
            next(c);
            parse_expr(c);
            op(c, p->is_block ? OP_NLR : OP_RETURN, 0);
            returned = 1;
        } else {
            assigns = c->tok.type == TK_IDENT && peek_type(c) == TK_ASSIGN;
            parse_expr(c);
        }
        if (c->tok.type != TK_DOT)
            break;
        next(c);
    }
    if (c->tok.type != terminator)
        cerror(c, "expected '.' between statements or %s", what);
    if (returned)
        return;
    if (p->is_block) {
        if (count == 0)
            op(c, OP_PUSH_NIL, 1);
        op(c, OP_RETURN, 0);
        return;
    }
    int sends = c->tell_fn == p && c->tell_end == p->ncode;
    if (count == 1 && !assigns && !sends) {
        op(c, OP_RETURN, 0);
        return;
    }
    if (count > 0)
        discard(c); /* which makes a last eventual send a tell */
    op(c, OP_PUSH_NIL, 1);
    op(c, OP_RETURN, 0);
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

/*
 * If the method does nothing but pass self and its arguments, in order, to
 * one primitive, return that primitive's number; otherwise -1. A method
 * that is one constant (self, nil, true or false) does nothing but call the
 * primitive that answers it. The interpreter runs such a method without
 * creating a context for it.
 */
static int wrapped_primitive(Proto *p)
{
    const uint8_t *code = p->code;
    int n = p->nargs, i = 0;
    if (!p->is_block && n == 0 && p->maxtemps == 0 && p->ncode == 2 &&
        code[0] <= OP_PUSH_FALSE && code[1] == OP_RETURN)
        return code[0]; /* the primitive for that constant */
    if (p->is_block || p->maxtemps != 0 || p->ncode != 2 * n + 5)
        return -1;
    if (code[i++] != OP_PUSH_SELF)
        return -1;
    for (int a = 0; a < n; a++, i += 2)
        if (code[i] != OP_PUSH_LOCAL || code[i + 1] != a)
            return -1;
    if (code[i] != OP_PRIM || code[i + 2] != n || code[i + 3] != OP_RETURN)
        return -1;
    if (strcmp(skep_prims[code[i + 1]].name, "_Restart") == 0)
        return -1;
    return code[i + 1];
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
    PUSH(p->src_embedded ? SOURCE_REF(p->src_off, p->srclen)
         : p->src ? str_new(v, p->src, p->srclen) : V_NIL);
    /* The caches are made when the method first runs (vat_new_context):
     * most methods of the kernel never run in a given vat. */
    PUSH(p->nsites ? MK_INT(p->nsites) : V_NIL);
    PUSH(p->intent ? str_new(v, p->intent, p->intentlen) : V_NIL);
    if (p->nexamples) {
        PUSH(VAL(vat_alloc_values(v, T_ARRAY, (size_t)p->nexamples)));
        for (int i = 0; i < p->nexamples; i++) {
            Value x = materialise(v, p->examples[i]);
            OBJ(ST(0))->f[i] = x;
        }
    } else {
        PUSH(V_NIL);
    }
    int nlocals = p->nargs + p->maxtemps;
    if (nlocals) {
        PUSH(VAL(vat_alloc_values(v, T_ARRAY, (size_t)nlocals)));
        for (int i = 0; i < nlocals; i++)
            if (p->seen[i]) {
                Value x = sym_intern(v, p->seen[i], p->seen_lens[i]);
                OBJ(ST(0))->f[i] = x;
            }
    } else {
        PUSH(V_NIL);
    }
    /* ST(0) names, ST(1) examples, ST(2) intent, ST(3) caches, ST(4) source,
     * ST(5) name, ST(6) code, ST(7) literals */
    int prim = p->is_unwritten ? -1 : wrapped_primitive(p);
    Obj *m = vat_alloc_values(v, T_METHOD, M_SIZE);
    m->f[M_CODE] = ST(6);
    m->f[M_LITS] = ST(7);
    m->f[M_NARGS] = MK_INT(p->nargs);
    m->f[M_NTEMPS] = MK_INT(p->maxtemps);
    m->f[M_MAXSTACK] = MK_INT(p->maxdepth + STACK_SLACK);
    m->f[M_NAME] = ST(5);
    m->f[M_FLAGS] = MK_INT((p->is_block ? METHOD_BLOCK : 0) |
                           (p->is_unwritten ? METHOD_UNWRITTEN : 0) |
                           (p->protects ? METHOD_PROTECTS : 0));
    m->f[M_SOURCE] = ST(4);
    m->f[M_PRIM] = prim < 0 ? V_NIL : MK_INT(prim);
    m->f[M_CACHES] = ST(3);
    m->f[M_INTENT] = ST(2);
    m->f[M_EXAMPLES] = ST(1);
    m->f[M_NAMES] = ST(0);
    POPN(8);
    return VAL(m);
}

/* ------------------------------------------------------------------ entry */

/* The VM's own compiler is trusted. Asked to, the VM holds it to what it
 * asks of any other maker of methods (verify.c), which is how the
 * verifier's rules are tried against everything this compiler makes. */
static int checked(Vat *v, Value method)
{
    char why[240];
    if (v->image->cfg.verify <= 0 ||
        method_verify(v, method, why, sizeof why))
        return 1;
    return vat_error(v, "the compiler made a method the VM would not run: %s",
                     why);
}

/*
 * Compile the next top-level statement of `src` starting at *pos. Returns 1
 * with the method in *out, 0 at end of input, or -1 with the vat's error set.
 * In COMPILE_METHODS mode `src` must be one object literal whose slots are
 * all methods; the result is a method that builds that object.
 */
int skep_compile(Vat *v, const char *src, size_t len, size_t *pos, Value *out,
                 int mode)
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
    c->fn = top;
    if (mode == COMPILE_METHODS) {
        c->runtime = 1;
        top->name = adup(c, "<compiled>", 10);
        parse_object(c);
        op(c, OP_RETURN, 0);
        if (c->tok.type != TK_EOF)
            cerror(c, "unexpected text after the method");
        *pos = len;
        *out = materialise(v, top);
        arena_free(c);
        free(c);
        return checked(v, *out);
    }
    top->is_toplevel = 1;
    top->name = adup(c, "<top>", 5);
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
    return checked(v, *out);
}

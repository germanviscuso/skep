/*
 * verify.c - looking at a method before the VM runs it.
 *
 * The interpreter trusts a method: it does not ask, at each instruction,
 * whether the stack has room, whether a variable's number is one the
 * context has, or whether a literal is the kind of thing the instruction
 * wants. That trust was earned by the compiler being part of the VM. A
 * compiler written in Skep, in the environment, can be changed from inside the
 * environment, so what it makes is checked here instead: a method that passes
 * cannot make the interpreter read or write outside a context, a code or
 * a literal array, whatever it does.
 *
 * What is checked is the agreement between a method and the interpreter:
 *
 *   - its numbers of arguments and temporaries, and that its stack never
 *     goes below empty nor above what the method says it needs, less the
 *     STACK_SLACK words the VM keeps for itself;
 *   - that every instruction is whole, and every jump lands on one;
 *   - that a place reached two ways is reached with the same stack depth;
 *   - that the code cannot run off its end;
 *   - that each literal is what its instruction takes it for: a selector
 *     for a send, a map for an object, a block's code for a block;
 *   - that a variable of an enclosing method is one that method has;
 *   - that a primitive exists and takes as many arguments as it is given.
 *
 * It does not check that the method does what anyone meant. Whether a
 * method may name a primitive at all is not decided here either: that is
 * for whoever is allowed to make methods (invariant 6).
 */
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_NEST 32 /* blocks inside blocks */

typedef struct Check {
    Vat *v;
    char *why;
    size_t whylen;
    int locals[MAX_NEST]; /* of this method and of those around it */
    int nest;             /* how many are around it */
    int depth;            /* methods inside literals inside methods */
    /* For a method that Skep code has put together (parts.c): it may not
     * name a primitive, and how much stack it needs and how many send
     * sites it has are worked out here and written into it, so that they
     * cannot be wrong. 2 for one put together by code that may itself
     * name primitives (`_MethodFromTrusted:`): it may name them too, and
     * the rest is worked out as for any other. */
    int made;
} Check;

static int fail(Check *c, const char *name, long pc, const char *fmt, long a,
                long b)
{
    char what[96];
    snprintf(what, sizeof what, fmt, a, b);
    if (pc >= 0)
        snprintf(c->why, c->whylen, "in %s at %ld: %s", name, pc, what);
    else
        snprintf(c->why, c->whylen, "in %s: %s", name, what);
    return 0;
}

static int small(Value x, int64_t lo, int64_t hi)
{
    return IS_INT(x) && INT_VAL(x) >= lo && INT_VAL(x) <= hi;
}

/* Values a method may hold to push as they are: numbers, text, symbols,
 * the three constants, and arrays of such. */
static int plain(Value x, int deep)
{
    if (!IS_PTR(x) || x == V_NIL || x == V_TRUE || x == V_FALSE)
        return 1;
    switch (obj_type(OBJ(x))) {
    case T_STRING:
    case T_SYMBOL:
    case T_FLOAT:
    case T_LARGE:
        return 1;
    case T_ARRAY:
        if (deep > 8)
            return 0;
        for (size_t i = 0; i < obj_size(OBJ(x)); i++)
            if (!plain(OBJ(x)->f[i], deep + 1))
                return 0;
        return 1;
    default:
        return 0;
    }
}

static int check_method(Check *c, Value method, int as_block);

static int check_map(Check *c, const char *name, Value map)
{
    Obj *m = OBJ(map);
    size_t size = obj_size(m);
    if (size < 1 || !small(m->f[0], 0, 255) ||
        size != 1 + 3 * (size_t)MAP_N(m))
        return fail(c, name, -1, "a map that is not whole", 0, 0);
    for (int64_t i = 0; i < MAP_N(m); i++)
        if (!is_type(MAP_NAME(m, i), T_SYMBOL) ||
            (MAP_SETTER(m, i) != V_NIL &&
             !is_type(MAP_SETTER(m, i), T_SYMBOL)) ||
            !small(MAP_FLAGS(m, i), 0, SLOT_PARENT | SLOT_ASSIGNABLE))
            return fail(c, name, -1, "a map with a slot %ld that is not one",
                        (long)i, 0);
    return 1;
}

static int check_code(Check *c, Obj *m, const char *name)
{
    Obj *code = OBJ(m->f[M_CODE]);
    const uint8_t *b = (const uint8_t *)bytes_ptr(code);
    long len = (long)bytes_len(code);
    Obj *lits = m->f[M_LITS] == V_NIL ? NULL : OBJ(m->f[M_LITS]);
    long nlits = lits ? (long)obj_size(lits) : 0;
    long locals = c->locals[0];
    long room = c->made ? 4096 - STACK_SLACK
                        : (long)INT_VAL(m->f[M_MAXSTACK]) - STACK_SLACK;
    long deepest = 0, last_site = -1;
    uint8_t site_used[256] = {0};
    int is_block = (INT_VAL(m->f[M_FLAGS]) & METHOD_BLOCK) != 0;
    Value caches = m->f[M_CACHES];
    long nsites = caches == V_NIL  ? 0
                  : IS_INT(caches) ? (long)(INT_VAL(caches) & 255)
                                   : (long)(obj_size(OBJ(caches)) / IC_WORDS);
    if (len < 1 || len > 65535)
        return fail(c, name, -1, "code of %ld bytes", len, 0);

    /* Where instructions start, and how deep the stack is on reaching
     * each: -1 where no instruction starts, -2 where one has not been
     * reached yet. */
    int *depth = malloc((size_t)len * sizeof *depth);
    long *todo = malloc((size_t)len * sizeof *todo);
    if (!depth || !todo)
        vat_fatal("out of memory");
    int ok = 1;
#define FAIL(pc, fmt, a, b)                                                   \
    do {                                                                      \
        ok = fail(c, name, pc, fmt, (long)(a), (long)(b));                    \
        goto done;                                                            \
    } while (0)
    for (long i = 0; i < len; i++)
        depth[i] = -1;
    for (long pc = 0; pc < len;) {
        int n = opcode_length(b[pc]);
        if (n == 0)
            FAIL(pc, "%ld is not an instruction", b[pc], 0);
        if (pc + n > len)
            FAIL(pc, "an instruction cut short by the end of the code", 0, 0);
        depth[pc] = -2;
        pc += n;
    }

    long ntodo = 0;
    depth[0] = 0;
    todo[ntodo++] = 0;
    while (ntodo) {
        long pc = todo[--ntodo];
        long d = depth[pc], after = d;
        int op = b[pc], n = opcode_length(op);
        long a1 = n > 1 ? b[pc + 1] : 0, a2 = n > 2 ? b[pc + 2] : 0;
        long a3 = n > 3 ? b[pc + 3] : 0;
        long jump = -1; /* a second place to go on from */
        int falls = 1;  /* goes on to the next instruction */
#define NEED(k)                                                               \
    do {                                                                      \
        if (d < (k))                                                          \
            FAIL(pc, "needs %ld on the stack and finds %ld", (k), d);         \
    } while (0)
#define LITERAL(k)                                                            \
    do {                                                                      \
        if ((k) >= nlits)                                                     \
            FAIL(pc, "literal %ld of %ld", (k), nlits);                       \
    } while (0)
        switch (op) {
        case OP_PUSH_SELF:
        case OP_PUSH_NIL:
        case OP_PUSH_TRUE:
        case OP_PUSH_FALSE:
        case OP_PUSH_INT8:
            after = d + 1;
            break;
        case OP_PUSH_LIT: {
            LITERAL(a1);
            Value x = lits->f[a1];
            /* A method goes on the stack to be put in a slot of an object
             * that is being made. A block's code never does, and neither
             * does a map. */
            if (is_type(x, T_METHOD)
                    ? (INT_VAL(OBJ(x)->f[M_FLAGS]) & METHOD_BLOCK) != 0
                    : !plain(x, 0))
                FAIL(pc, "literal %ld is not something to push", a1, 0);
            after = d + 1;
            break;
        }
        case OP_PUSH_LOCAL:
            if (a1 >= locals)
                FAIL(pc, "variable %ld of %ld", a1, locals);
            after = d + 1;
            break;
        case OP_STORE_LOCAL:
            NEED(1);
            if (a1 >= locals)
                FAIL(pc, "variable %ld of %ld", a1, locals);
            break;
        case OP_PUSH_OUTER:
        case OP_STORE_OUTER:
            /* The contexts around a block's are those of the methods it
             * is written in, in order. A method has none around it. */
            if (a1 > c->nest || (a1 > 0 && !is_block))
                FAIL(pc, "a variable %ld methods out, of %ld", a1, c->nest);
            if (a2 >= c->locals[a1])
                FAIL(pc, "variable %ld of %ld, further out", a2,
                     c->locals[a1]);
            if (op == OP_STORE_OUTER)
                NEED(1);
            else
                after = d + 1;
            break;
        case OP_POP:
            NEED(1);
            after = d - 1;
            break;
        case OP_SEND:
            LITERAL(a1);
            if (!is_type(lits->f[a1], T_SYMBOL))
                FAIL(pc, "literal %ld is not a selector", a1, 0);
            if (a3 != IC_NO_SITE && !c->made && a3 >= nsites)
                FAIL(pc, "send site %ld of %ld", a3, nsites);
            /* A site remembers what one send found. Two sends with one
             * site would each be handed what the other looked up. */
            if (a3 != IC_NO_SITE && site_used[a3])
                FAIL(pc, "send site %ld, which another send has", a3, 0);
            if (a3 != IC_NO_SITE) {
                site_used[a3] = 1;
                if (a3 > last_site)
                    last_site = a3;
            }
            NEED(a2 + 1);
            after = d - a2;
            break;
        case OP_PRIM:
            if (a1 >= skep_nprims)
                FAIL(pc, "primitive %ld of %ld", a1, skep_nprims);
            /* Code made from parts may not name a primitive. The two that
             * `<-` is compiled to are not named by anybody: they are what
             * that piece of syntax means, they give nothing that `<-` in
             * a method the VM compiled does not, and they check what
             * they are handed themselves. */
            if (c->made == 1 && skep_prims[a1].fn != vat_eventual_send &&
                skep_prims[a1].fn != vat_eventual_tell)
                FAIL(pc, "it names a primitive, which only trusted "
                         "code may", 0, 0);
            if (skep_prims[a1].argc != a2)
                FAIL(pc, "primitive %ld given %ld arguments", a1, a2);
            NEED(a2 + 1);
            after = d - a2;
            break;
        case OP_ASSIGN_SELF:
            LITERAL(a1);
            LITERAL(a2);
            if (!is_type(lits->f[a1], T_SYMBOL) ||
                !is_type(lits->f[a2], T_SYMBOL))
                FAIL(pc, "an assignment whose names are not symbols", 0, 0);
            NEED(1);
            /* When the name is not a slot that can be assigned, the
             * interpreter sends the setter: for a moment the receiver is
             * on the stack under the value. A method whose deepest
             * moment is such an assignment needs that word. */
            if (d + 1 > room)
                FAIL(pc, "the stack would hold %ld, more than its %ld",
                     d + 1, room);
            if (d + 1 > deepest)
                deepest = d + 1;
            break;
        case OP_MAKE_OBJECT:
            LITERAL(a1);
            if (!is_type(lits->f[a1], T_MAP))
                FAIL(pc, "literal %ld is not a map", a1, 0);
            NEED(MAP_N(OBJ(lits->f[a1])));
            after = d - (long)MAP_N(OBJ(lits->f[a1])) + 1;
            break;
        case OP_MAKE_ARRAY:
            NEED(a1);
            after = d - a1 + 1;
            break;
        case OP_MAKE_BLOCK:
            LITERAL(a1);
            if (!is_type(lits->f[a1], T_METHOD) ||
                !(INT_VAL(OBJ(lits->f[a1])->f[M_FLAGS]) & METHOD_BLOCK))
                FAIL(pc, "literal %ld is not a block's code", a1, 0);
            after = d + 1;
            break;
        case OP_RETURN:
        case OP_NLR:
            NEED(1);
            falls = 0;
            break;
        case OP_RETURN_SELF:
            falls = 0;
            break;
        case OP_JUMP:
            jump = pc + 3 + ((a1 << 8) | a2);
            falls = 0;
            break;
        case OP_JUMP_BACK:
            jump = pc + 3 - ((a1 << 8) | a2);
            falls = 0;
            break;
        case OP_JUMP_IF_TRUE:
        case OP_JUMP_IF_FALSE:
            NEED(1);
            after = d - 1;
            jump = pc + 3 + ((a1 << 8) | a2);
            break;
        }
        if (after > room)
            FAIL(pc, "a stack %ld deep where the method allows %ld", after,
                 room);
        if (after > deepest)
            deepest = after;
        for (int way = 0; way < 2; way++) {
            long next = way ? jump : pc + n;
            if (way ? jump == -1 : !falls)
                continue;
            if (next < 0 || next >= len || depth[next] == -1)
                FAIL(pc, way ? "a jump to %ld, where no instruction starts"
                             : "code that runs off its end",
                     next, 0);
            if (depth[next] == -2) {
                depth[next] = (int)after;
                todo[ntodo++] = next;
            } else if (depth[next] != after) {
                FAIL(next, "reached with %ld on the stack and with %ld",
                     depth[next], after);
            }
        }
    }
    if (c->made) {
        /* Sites are numbered from 0 with none left out, as the VM's
         * compiler numbers them: the caches are an array of that many. */
        for (long s = 0; s <= last_site; s++)
            if (!site_used[s])
                FAIL(-1, "send sites up to %ld, but none numbered %ld",
                     last_site, s);
        m->f[M_MAXSTACK] = MK_INT(deepest + STACK_SLACK);
        m->f[M_CACHES] = last_site < 0 ? V_NIL : MK_INT(last_site + 1);
    }
#undef NEED
#undef LITERAL
#undef FAIL
done:
    free(depth);
    free(todo);
    return ok;
}

/* Is it a method that is one constant, and does it name the primitive for
 * that one? Such a claim gives a method nothing, so any may make it. */
static int is_constant(const Obj *m)
{
    if (!is_type(m->f[M_CODE], T_BYTES) || bytes_len(OBJ(m->f[M_CODE])) != 2 ||
        m->f[M_NARGS] != MK_INT(0))
        return 0;
    const uint8_t *code = (const uint8_t *)bytes_ptr(OBJ(m->f[M_CODE]));
    return code[0] <= OP_PUSH_FALSE && code[1] == OP_RETURN &&
           m->f[M_PRIM] == MK_INT(code[0]);
}

static int check_method(Check *c, Value method, int as_block)
{
    if (!is_type(method, T_METHOD) || obj_size(OBJ(method)) != M_SIZE)
        return fail(c, "a method", -1, "something that is not a method", 0, 0);
    Obj *m = OBJ(method);
    char name[64] = "?";
    if (is_type(m->f[M_NAME], T_SYMBOL))
        snprintf(name, sizeof name, "%.*s",
                 (int)(bytes_len(OBJ(m->f[M_NAME])) < 60
                           ? bytes_len(OBJ(m->f[M_NAME]))
                           : 60),
                 bytes_ptr(OBJ(m->f[M_NAME])));
    if (!is_type(m->f[M_NAME], T_SYMBOL))
        return fail(c, name, -1, "a method without a name", 0, 0);
    if (!small(m->f[M_FLAGS], 0, 15) ||
        ((INT_VAL(m->f[M_FLAGS]) & METHOD_BLOCK) != 0) != (as_block != 0))
        return fail(c, name, -1, as_block ? "a method where a block's code "
                                            "belongs"
                                          : "a block's code where a method "
                                            "belongs", 0, 0);
    if (!small(m->f[M_NARGS], 0, 255) || !small(m->f[M_NTEMPS], 0, 255) ||
        INT_VAL(m->f[M_NARGS]) + INT_VAL(m->f[M_NTEMPS]) > 255)
        return fail(c, name, -1, "more variables than a context can number",
                    0, 0);
    if (!c->made && !small(m->f[M_MAXSTACK], STACK_SLACK, 4096))
        return fail(c, name, -1, "a stack of no size the VM would give", 0, 0);
    if (c->made == 1 && ((m->f[M_PRIM] != V_NIL && !is_constant(m)) ||
                    (INT_VAL(m->f[M_FLAGS]) & METHOD_PROTECTS)))
        return fail(c, name, -1, "it claims what only trusted code may "
                                 "give a method", 0, 0);
    if (m->f[M_PRIM] != V_NIL &&
        (!small(m->f[M_PRIM], 0, skep_nprims - 1) ||
         skep_prims[INT_VAL(m->f[M_PRIM])].argc != INT_VAL(m->f[M_NARGS])))
        return fail(c, name, -1, "it says it only calls a primitive that "
                                 "is not there or takes other arguments",
                    0, 0);
    if (m->f[M_LITS] != V_NIL && !is_type(m->f[M_LITS], T_ARRAY))
        return fail(c, name, -1, "literals that are not an array", 0, 0);
    Value caches = m->f[M_CACHES];
    if (caches != V_NIL && !IS_INT(caches) && !is_type(caches, T_ARRAY))
        return fail(c, name, -1, "caches that are not caches", 0, 0);
    c->locals[0] = (int)(INT_VAL(m->f[M_NARGS]) + INT_VAL(m->f[M_NTEMPS]));

    /* What is declared and not written has no code to run. */
    if (!(INT_VAL(m->f[M_FLAGS]) & METHOD_UNWRITTEN)) {
        if (!is_type(m->f[M_CODE], T_BYTES))
            return fail(c, name, -1, "code that is not bytes", 0, 0);
        if (!check_code(c, m, name))
            return 0;
    }

    /* The literals that are themselves code or maps. A block's code sees
     * this method's variables one step further out. */
    if (++c->depth > 64)
        return fail(c, name, -1, "methods inside methods, too deep", 0, 0);
    Obj *lits = m->f[M_LITS] == V_NIL ? NULL : OBJ(m->f[M_LITS]);
    for (size_t i = 0; lits && i < obj_size(lits); i++) {
        Value x = lits->f[i];
        if (is_type(x, T_MAP)) {
            if (!check_map(c, name, x))
                return 0;
        } else if (is_type(x, T_METHOD)) {
            int block = (INT_VAL(OBJ(x)->f[M_FLAGS]) & METHOD_BLOCK) != 0;
            Check inner = *c;
            if (block) {
                if (c->nest + 1 >= MAX_NEST)
                    return fail(c, name, -1, "blocks inside blocks, too deep",
                                0, 0);
                memmove(inner.locals + 1, c->locals,
                        (size_t)(c->nest + 1) * sizeof c->locals[0]);
                inner.nest = c->nest + 1;
            } else {
                inner.nest = 0;
            }
            if (!check_method(&inner, x, block))
                return 0;
        } else if (!plain(x, 0)) {
            return fail(c, name, -1, "literal %ld is nothing a method holds",
                        (long)i, 0);
        }
    }
    if (m->f[M_EXAMPLES] != V_NIL) {
        if (!is_type(m->f[M_EXAMPLES], T_ARRAY))
            return fail(c, name, -1, "examples that are not an array", 0, 0);
        Obj *ex = OBJ(m->f[M_EXAMPLES]);
        for (size_t i = 0; i < obj_size(ex); i++) {
            Check inner = *c;
            inner.nest = 0;
            if (!check_method(&inner, ex->f[i], 0))
                return 0;
        }
    }
    c->depth--;
    return 1;
}

static int verify(Vat *v, Value method, int made, char *why, size_t whylen)
{
    Check c;
    memset(&c, 0, sizeof c);
    c.v = v;
    c.why = why;
    c.whylen = whylen;
    c.made = made;
    if (whylen)
        why[0] = 0;
    return check_method(&c, method, 0);
}

int method_verify(Vat *v, Value method, char *why, size_t whylen)
{
    return verify(v, method, 0, why, whylen);
}

/* The same for a method put together from parts, which is also finished
 * here: its stack and its send sites are counted and written into it, and
 * those of the methods inside it. Nothing is written if it does not pass
 * as far as the place that fails; it is then not to be used. `trusted`
 * is for parts from code that may name primitives itself. */
int method_finish(Vat *v, Value method, int trusted, char *why, size_t whylen)
{
    return verify(v, method, trusted ? 2 : 1, why, whylen);
}

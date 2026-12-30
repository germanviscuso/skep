/*
 * parts.c - a method as parts that Skep code can read, and parts put
 * together into a method.
 *
 * This is what a compiler written in Skep stands on. It reads what the
 * VM's compiler made, to be measured against it, and it makes methods of
 * its own. The parts of a method are an array:
 *
 *    1 name          a symbol
 *    2 arguments     how many
 *    3 temporaries   how many
 *    4 flags         1 for a block's code, 2 for a method that is declared
 *                    and not written (4, set by the VM's compiler for a
 *                    method that protects, cannot be given)
 *    5 code          an array of the bytes; one not written may have nil
 *    6 literals      an array, or nil. A number, a string or a symbol
 *                    stands for itself. { #method. parts } is a method
 *                    inside this one: a block's code, or a method of an
 *                    object the code makes. { #map. { {name. flags} ... } }
 *                    is the shape of such an object: flags 1 for a parent
 *                    slot, 2 for one that can be assigned.
 *    7 names         of the arguments and temporaries, symbols, or nil
 *    8 source        a string, or nil
 *    9 intent        a string, or nil
 *   10 origin        a symbol, or nil
 *   11 status        a symbol, or nil
 *   12 examples      an array of parts, or nil
 *
 * and three more that the VM works out, which are there to be read and are
 * not taken from anyone: the stack the method needs, the primitive it does
 * nothing but call, and how many send sites it has.
 *
 * A method made from parts is checked before it exists (verify.c), and
 * cannot name a primitive (invariant 6). Nothing of the parts is kept in
 * the method that could be changed afterwards: the arrays are copied.
 */
#include "vm.h"

#include <string.h>

enum {
    D_NAME,
    D_NARGS,
    D_NTEMPS,
    D_FLAGS,
    D_CODE,
    D_LITS,
    D_NAMES,
    D_SOURCE,
    D_INTENT,
    D_ORIGIN,
    D_STATUS,
    D_EXAMPLES,
    D_GIVEN, /* how many the maker gives */
    D_STACK = D_GIVEN,
    D_PRIM,
    D_SITES,
    D_SIZE
};

#define MAX_INSIDE 40 /* methods inside methods */
#define P_RECV (OBJ(v->ctx)->f[v->pbase])
#define P_ARG(i) (OBJ(v->ctx)->f[v->pbase + 1 + (i)])

static Value sym(Vat *v, const char *s) { return sym_intern(v, s, strlen(s)); }

/* { tag. what }, where `what` is on top of the root stack and is taken
 * off it. */
static Value tagged(Vat *v, const char *tag)
{
    PUSH(sym(v, tag));
    Obj *pair = vat_alloc_values(v, T_ARRAY, 2);
    pair->f[0] = ST(0);
    pair->f[1] = ST(1);
    POPN(2);
    return VAL(pair);
}

/* ---------------------------------------------------------- taking apart */

static Value map_parts(Vat *v, Value map)
{
    PUSH(map);
    PUSH(VAL(vat_alloc_values(v, T_ARRAY, (size_t)MAP_N(OBJ(map)))));
    for (int64_t i = 0; i < MAP_N(OBJ(ST(1))); i++) {
        Obj *pair = vat_alloc_values(v, T_ARRAY, 2);
        pair->f[0] = MAP_NAME(OBJ(ST(1)), i);
        pair->f[1] = MAP_FLAGS(OBJ(ST(1)), i);
        OBJ(ST(0))->f[i] = VAL(pair);
    }
    Value result = tagged(v, "map");
    POPN(1);
    return result;
}

static Value method_parts(Vat *v, Value method);

/* An array of the parts of each method in `methods`, which is on top of
 * the root stack and stays there. */
static Value each_parts(Vat *v)
{
    size_t n = obj_size(OBJ(ST(0)));
    PUSH(VAL(vat_alloc_values(v, T_ARRAY, n)));
    for (size_t i = 0; i < n; i++) {
        Value x = method_parts(v, OBJ(ST(1))->f[i]);
        OBJ(ST(0))->f[i] = x;
    }
    Value result = ST(0);
    POPN(1);
    return result;
}

static Value method_parts(Vat *v, Value method)
{
    PUSH(method);
    PUSH(VAL(vat_alloc_values(v, T_ARRAY, D_SIZE)));
#define M OBJ(ST(1))
#define D OBJ(ST(0))
    D->f[D_NAME] = M->f[M_NAME];
    D->f[D_NARGS] = M->f[M_NARGS];
    D->f[D_NTEMPS] = M->f[M_NTEMPS];
    D->f[D_FLAGS] = M->f[M_FLAGS];
    D->f[D_INTENT] = M->f[M_INTENT];
    D->f[D_ORIGIN] = M->f[M_ORIGIN];
    D->f[D_STATUS] = M->f[M_STATUS];
    D->f[D_STACK] = M->f[M_MAXSTACK];
    D->f[D_PRIM] = M->f[M_PRIM];
    Value caches = M->f[M_CACHES];
    D->f[D_SITES] = caches == V_NIL  ? MK_INT(0)
                    : IS_INT(caches) ? MK_INT(INT_VAL(caches) & 255)
                                     : MK_INT((int64_t)(obj_size(OBJ(caches)) /
                                                        IC_WORDS));
    if (is_type(M->f[M_CODE], T_BYTES)) {
        size_t n = bytes_len(OBJ(M->f[M_CODE]));
        Obj *code = vat_alloc_values(v, T_ARRAY, n);
        const uint8_t *b = (const uint8_t *)bytes_ptr(OBJ(M->f[M_CODE]));
        for (size_t i = 0; i < n; i++)
            code->f[i] = MK_INT(b[i]);
        D->f[D_CODE] = VAL(code);
    }
    if (M->f[M_LITS] != V_NIL) {
        size_t n = obj_size(OBJ(M->f[M_LITS]));
        PUSH(VAL(vat_alloc_values(v, T_ARRAY, n)));
        for (size_t i = 0; i < n; i++) {
            Value x = OBJ(OBJ(ST(2))->f[M_LITS])->f[i];
            if (is_type(x, T_METHOD)) {
                PUSH(method_parts(v, x));
                x = tagged(v, "method");
            } else if (is_type(x, T_MAP)) {
                x = map_parts(v, x);
            }
            OBJ(ST(0))->f[i] = x;
        }
        OBJ(ST(1))->f[D_LITS] = ST(0);
        POPN(1);
    }
    if (M->f[M_NAMES] != V_NIL) {
        size_t n = obj_size(OBJ(M->f[M_NAMES]));
        Obj *names = vat_alloc_values(v, T_ARRAY, n);
        memcpy(names->f, OBJ(M->f[M_NAMES])->f, n * sizeof(Value));
        D->f[D_NAMES] = VAL(names);
    }
    {
        Value source = method_source(v, ST(1));
        D->f[D_SOURCE] = source;
    }
    if (M->f[M_EXAMPLES] != V_NIL) {
        PUSH(M->f[M_EXAMPLES]);
        Value all = each_parts(v);
        POPN(1);
        D->f[D_EXAMPLES] = all;
    }
#undef M
#undef D
    Value result = ST(0);
    POPN(2);
    return result;
}

int method_parts_prim(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_METHOD)) {
        vat_error(v, "not a method");
        return PRIM_FAIL;
    }
    *res = method_parts(v, P_RECV);
    return PRIM_OK;
}

/* ------------------------------------------------------ putting together */

static int wrong(Vat *v, const char *what)
{
    vat_error(v, "these are not the parts of a method: %s", what);
    return 0;
}

static int count(Value x, int64_t hi)
{
    return IS_INT(x) && INT_VAL(x) >= 0 && INT_VAL(x) <= hi;
}

static int is_array(Value x, size_t at_least)
{
    return is_type(x, T_ARRAY) && obj_size(OBJ(x)) >= at_least;
}

static int tag_is(Value pair, const char *tag)
{
    Value t = OBJ(pair)->f[0];
    return is_type(t, T_SYMBOL) && bytes_len(OBJ(t)) == strlen(tag) &&
           memcmp(bytes_ptr(OBJ(t)), tag, strlen(tag)) == 0;
}

/* The map that { {name. flags} ... } describes, or 0. */
static Value make_map(Vat *v, Value slots)
{
    if (!is_array(slots, 0) || obj_size(OBJ(slots)) > 255)
        return (Value)wrong(v, "a map's slots are an array of at most 255");
    size_t n = obj_size(OBJ(slots));
    for (size_t i = 0; i < n; i++) {
        Value pair = OBJ(slots)->f[i];
        if (!is_array(pair, 2) || obj_size(OBJ(pair)) != 2 ||
            !is_type(OBJ(pair)->f[0], T_SYMBOL) ||
            !count(OBJ(pair)->f[1], SLOT_PARENT | SLOT_ASSIGNABLE))
            return (Value)wrong(v, "a slot of a map is { name. flags }");
    }
    PUSH(slots);
    Obj *m = vat_alloc_values(v, T_MAP, 1 + 3 * n);
    m->f[0] = MK_INT((int64_t)n);
    PUSH(VAL(m));
    for (size_t i = 0; i < n; i++) {
        Obj *pair = OBJ(OBJ(ST(1))->f[i]);
        MAP_NAME(OBJ(ST(0)), (int64_t)i) = pair->f[0];
        MAP_FLAGS(OBJ(ST(0)), (int64_t)i) = pair->f[1];
        if (INT_VAL(pair->f[1]) & SLOT_ASSIGNABLE) {
            /* What assigns to it is the name with a colon after. */
            char setter[256];
            size_t len = bytes_len(OBJ(pair->f[0]));
            if (len + 1 >= sizeof setter) {
                POPN(2);
                return (Value)wrong(v, "a slot's name is too long");
            }
            memcpy(setter, bytes_ptr(OBJ(pair->f[0])), len);
            setter[len] = ':';
            Value s = sym_intern(v, setter, len + 1);
            MAP_SETTER(OBJ(ST(0)), (int64_t)i) = s;
        }
    }
    Value result = ST(0);
    POPN(2);
    return result;
}

enum { TRUSTED_KERNEL = 2 };

/* The method these parts describe, not yet checked, or 0 with the vat's
 * error set. `trusted` parts may say what only the VM's own compiler
 * says otherwise: that the method protects, and which primitive it does
 * nothing but call. */
static Value make_method(Vat *v, Value parts, int inside, int trusted)
{
    if (inside > MAX_INSIDE)
        return (Value)wrong(v, "methods inside methods, too deep");
    if (!is_array(parts, D_GIVEN))
        return (Value)wrong(v, "they are an array of twelve or more");
    Obj *d = OBJ(parts);
    if (!is_type(d->f[D_NAME], T_SYMBOL))
        return (Value)wrong(v, "the name is a symbol");
    if (!count(d->f[D_NARGS], 255) || !count(d->f[D_NTEMPS], 255))
        return (Value)wrong(v, "arguments and temporaries are counts");
    if (!count(d->f[D_FLAGS], METHOD_BLOCK | METHOD_UNWRITTEN |
                                  (trusted ? METHOD_PROTECTS : 0)))
        return (Value)wrong(v, "the flags are 0 to 3");
    int full = trusted && obj_size(d) >= D_SIZE;
    if (full && ((d->f[D_PRIM] != V_NIL &&
                  !count(d->f[D_PRIM], skep_nprims - 1)) ||
                 !count(d->f[D_STACK], 4096) ||
                 INT_VAL(d->f[D_STACK]) < STACK_SLACK ||
                 !count(d->f[D_SITES], 256)))
        return (Value)wrong(v, "the stack, the primitive and the send "
                               "sites are counts");
    int unwritten = (INT_VAL(d->f[D_FLAGS]) & METHOD_UNWRITTEN) != 0;
    /* A method that is not written has no code that is ever run. The
     * VM's compiler gives it an instruction all the same, and so may
     * whoever else makes one. */
    if (d->f[D_CODE] == V_NIL ? !unwritten
                              : !is_array(d->f[D_CODE], unwritten ? 0 : 1) ||
                                    obj_size(OBJ(d->f[D_CODE])) > 65535)
        return (Value)wrong(v, "the code is an array of bytes, and only a "
                               "method that is not written can be without");
    for (size_t i = 0;
         d->f[D_CODE] != V_NIL && i < obj_size(OBJ(d->f[D_CODE])); i++)
        if (!count(OBJ(d->f[D_CODE])->f[i], 255))
            return (Value)wrong(v, "the code is an array of bytes");
    if (d->f[D_LITS] != V_NIL &&
        (!is_array(d->f[D_LITS], 0) || obj_size(OBJ(d->f[D_LITS])) > 256))
        return (Value)wrong(v, "the literals are an array of at most 256");
    if (d->f[D_NAMES] != V_NIL) {
        if (!is_array(d->f[D_NAMES], 0) ||
            (int64_t)obj_size(OBJ(d->f[D_NAMES])) !=
                INT_VAL(d->f[D_NARGS]) + INT_VAL(d->f[D_NTEMPS]))
            return (Value)wrong(v, "there is a name for each argument and "
                                   "temporary, or none at all");
        for (size_t i = 0; i < obj_size(OBJ(d->f[D_NAMES])); i++)
            if (OBJ(d->f[D_NAMES])->f[i] != V_NIL &&
                !is_type(OBJ(d->f[D_NAMES])->f[i], T_SYMBOL))
                return (Value)wrong(v, "the names are symbols");
    }
    /* A method of the kernel says where in the kernel's text it is. */
    int placed = trusted == TRUSTED_KERNEL && IS_INT(d->f[D_SOURCE]);
    if ((d->f[D_SOURCE] != V_NIL && !placed &&
         !is_type(d->f[D_SOURCE], T_STRING)) ||
        (d->f[D_INTENT] != V_NIL && !is_type(d->f[D_INTENT], T_STRING)))
        return (Value)wrong(v, "source and intent are strings");
    if ((d->f[D_ORIGIN] != V_NIL && !is_type(d->f[D_ORIGIN], T_SYMBOL)) ||
        (d->f[D_STATUS] != V_NIL && !is_type(d->f[D_STATUS], T_SYMBOL)))
        return (Value)wrong(v, "origin and status are symbols");
    if (d->f[D_EXAMPLES] != V_NIL && !is_array(d->f[D_EXAMPLES], 0))
        return (Value)wrong(v, "the examples are an array of parts");

    PUSH(parts);
    PUSH(VAL(vat_alloc_values(v, T_METHOD, M_SIZE)));
#define D OBJ(ST(1))
#define M OBJ(ST(0))
    M->f[M_NAME] = D->f[D_NAME];
    M->f[M_NARGS] = D->f[D_NARGS];
    M->f[M_NTEMPS] = D->f[D_NTEMPS];
    M->f[M_FLAGS] = D->f[D_FLAGS];
    M->f[M_MAXSTACK] = MK_INT(STACK_SLACK); /* until it is counted */
    if (full) {
        /* The verifier counts these again, when there is one. */
        M->f[M_MAXSTACK] = D->f[D_STACK];
        M->f[M_PRIM] = D->f[D_PRIM];
        if (INT_VAL(D->f[D_SITES]) > 0)
            M->f[M_CACHES] = D->f[D_SITES];
    }
    M->f[M_SOURCE] = D->f[D_SOURCE];
    M->f[M_INTENT] = D->f[D_INTENT];
    M->f[M_ORIGIN] = D->f[D_ORIGIN];
    M->f[M_STATUS] = D->f[D_STATUS];
    if (D->f[D_CODE] != V_NIL) {
        size_t n = obj_size(OBJ(D->f[D_CODE]));
        Obj *code = bytes_alloc(v, T_BYTES, n);
        uint8_t *b = (uint8_t *)bytes_ptr(code);
        for (size_t i = 0; i < n; i++)
            b[i] = (uint8_t)INT_VAL(OBJ(D->f[D_CODE])->f[i]);
        M->f[M_CODE] = VAL(code);
        /* A method that is one constant is run as the primitive for it,
         * whoever made it: the first four, in the order of what pushes
         * them (compile.c, wrapped_primitive). */
        if (!full && n == 2 && b[0] <= OP_PUSH_FALSE && b[1] == OP_RETURN &&
            D->f[D_NARGS] == MK_INT(0) && D->f[D_NTEMPS] == MK_INT(0) &&
            D->f[D_FLAGS] == MK_INT(0))
            M->f[M_PRIM] = MK_INT(b[0]);
    }
    if (D->f[D_NAMES] != V_NIL) {
        size_t n = obj_size(OBJ(D->f[D_NAMES]));
        Obj *names = vat_alloc_values(v, T_ARRAY, n);
        memcpy(names->f, OBJ(D->f[D_NAMES])->f, n * sizeof(Value));
        M->f[M_NAMES] = VAL(names);
    }
    if (D->f[D_LITS] != V_NIL) {
        size_t n = obj_size(OBJ(D->f[D_LITS]));
        Obj *lits = vat_alloc_values(v, T_ARRAY, n);
        M->f[M_LITS] = VAL(lits);
        for (size_t i = 0; i < n; i++) {
            Value x = OBJ(D->f[D_LITS])->f[i];
            if (is_type(x, T_ARRAY)) {
                if (obj_size(OBJ(x)) == 2 && tag_is(x, "method"))
                    x = make_method(v, OBJ(x)->f[1], inside + 1, trusted);
                else if (obj_size(OBJ(x)) == 2 && tag_is(x, "map"))
                    x = make_map(v, OBJ(x)->f[1]);
                else
                    x = (Value)wrong(v, "an array among the literals is "
                                        "{ #method. parts } or { #map. slots }");
                if (!x) {
                    POPN(2);
                    return 0;
                }
            } else if (IS_PTR(x) && x != V_NIL && x != V_TRUE &&
                       x != V_FALSE && !is_type(x, T_STRING) &&
                       !is_type(x, T_SYMBOL) && !is_type(x, T_FLOAT)) {
                POPN(2);
                return (Value)wrong(v, "a literal is a number, a string, a "
                                       "symbol, a method or a map");
            }
            OBJ(M->f[M_LITS])->f[i] = x;
        }
    }
    if (D->f[D_EXAMPLES] != V_NIL) {
        size_t n = obj_size(OBJ(D->f[D_EXAMPLES]));
        Obj *all = vat_alloc_values(v, T_ARRAY, n);
        M->f[M_EXAMPLES] = VAL(all);
        for (size_t i = 0; i < n; i++) {
            Value x = make_method(v, OBJ(D->f[D_EXAMPLES])->f[i], inside + 1,
                                  trusted);
            if (!x) {
                POPN(2);
                return 0;
            }
            OBJ(M->f[M_EXAMPLES])->f[i] = x;
        }
    }
#undef D
#undef M
    Value result = ST(0);
    POPN(2);
    return result;
}

static int method_from(Vat *v, Value *res, int trusted)
{
    char why[240];
    Value m = make_method(v, P_ARG(0), 0, trusted);
    if (!m)
        return PRIM_FAIL;
    if (v->image->cfg.verify >= 0 &&
        !method_finish(v, m, trusted, why, sizeof why)) {
        vat_error(v, "this would not be a method the VM can run: %s", why);
        return PRIM_FAIL;
    }
    *res = m;
    return PRIM_OK;
}

/* A method of the kernel's own, compiled before (load.c), or 0. */
Value method_of_kernel(Vat *v, Value parts)
{
    char why[240];
    Value m = make_method(v, parts, 0, TRUSTED_KERNEL);
    if (m && v->image->cfg.verify > 0 &&
        !method_verify(v, m, why, sizeof why)) {
        vat_error(v, "the kernel has a method the VM cannot run: %s", why);
        return 0;
    }
    return m;
}

/* `_MethodFrom: parts`: the method, if the verifier lets it be one. */
int method_from_prim(Vat *v, Value *res) { return method_from(v, res, 0); }

/*
 * `_MethodFromTrusted: parts`: the same, and the method may name
 * primitives. Nothing is given away by that: only code that names a
 * primitive can ask for this, and such code can name any other. It is how
 * a compiler written in Skep makes the methods of a text that is trusted
 * as the kernel is: a program's file, when the host hands its runner an
 * object that asks for this.
 */
int method_from_trusted_prim(Vat *v, Value *res)
{
    return method_from(v, res, 1);
}

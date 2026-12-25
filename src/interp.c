/*
 * interp.c - the bytecode interpreter.
 *
 * The interpreter is stackless with respect to the C stack: a send never
 * recurses in C. Each activation is a context object in the vat's heap, and
 * the interpreter's whole state is the pointer to the current one. That is
 * what lets skep_run stop when fuel runs out and pick up again later, and it
 * is what will let a vat be snapshotted, suspended while a method is being
 * synthesised, or moved to another machine.
 *
 * Any instruction that can allocate first writes pc and sp back into the
 * context (SAVE), and reloads its cached pointers afterwards (LOAD), because
 * the collector moves objects.
 */
#include "vm.h"

#include <stdarg.h>
#include <stdio.h>

#define MAX_CONTEXT_DEPTH 100000

int vat_error(Vat *v, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(v->err, sizeof v->err, fmt, ap);
    va_end(ap);
    return -1;
}

static const char *sym_text(Value s)
{
    return is_type(s, T_SYMBOL) ? bytes_ptr(OBJ(s)) : "?";
}

static void build_trace(Vat *v)
{
    size_t used = 0;
    int shown = 0;
    v->trace[0] = 0;
    for (Value c = v->ctx; c != V_NIL; c = OBJ(c)->f[C_SENDER]) {
        if (shown++ == 16) {
            snprintf(v->trace + used, sizeof v->trace - used, "  ...\n");
            break;
        }
        Obj *m = OBJ(OBJ(c)->f[C_METHOD]);
        int block = (int)(INT_VAL(m->f[M_FLAGS]) & METHOD_BLOCK);
        int w = snprintf(v->trace + used, sizeof v->trace - used, "  in %s%s\n",
                         block ? "a block in " : "", sym_text(m->f[M_NAME]));
        if (w < 0 || (size_t)w >= sizeof v->trace - used)
            break;
        used += (size_t)w;
    }
}

Obj *vat_new_context(Vat *v)
{
    Obj *m = OBJ(ST(0));
    int64_t nargs = INT_VAL(m->f[M_NARGS]);
    int64_t ntemps = INT_VAL(m->f[M_NTEMPS]);
    int64_t maxstack = INT_VAL(m->f[M_MAXSTACK]);
    int64_t depth = v->ctx == V_NIL ? 0 : INT_VAL(OBJ(v->ctx)->f[C_DEPTH]) + 1;
    if (depth > MAX_CONTEXT_DEPTH) {
        vat_error(v, "call depth exceeded %d (runaway recursion?)",
                  MAX_CONTEXT_DEPTH);
        return NULL;
    }
    Obj *c = vat_alloc_values(v, T_CONTEXT,
                              (size_t)(C_FIXED + nargs + ntemps + maxstack));
    c->f[C_SENDER] = v->ctx;
    c->f[C_METHOD] = ST(0);
    c->f[C_PC] = MK_INT(0);
    c->f[C_SP] = MK_INT(C_FIXED + nargs + ntemps);
    c->f[C_SELF] = ST(1);
    c->f[C_DEPTH] = MK_INT(depth);
    return c;
}

/* Run `method` with the receiver and arguments on the caller's stack. */
static int activate(Vat *v, Value method, int argc)
{
    Obj *m = OBJ(method);
    if (INT_VAL(m->f[M_NARGS]) != argc)
        return vat_error(v, "'%s' takes %d argument(s), not %d",
                         sym_text(m->f[M_NAME]), (int)INT_VAL(m->f[M_NARGS]),
                         argc);
    Obj *caller = OBJ(v->ctx);
    int64_t sp = INT_VAL(caller->f[C_SP]);
    PUSH(caller->f[sp - argc - 1]);
    PUSH(method);
    Obj *c = vat_new_context(v);
    POPN(2);
    if (!c)
        return -1;
    caller = OBJ(v->ctx);
    for (int i = 0; i < argc; i++)
        c->f[C_FIXED + i] = caller->f[sp - argc + i];
    caller->f[C_SP] = MK_INT(sp - argc - 1);
    v->ctx = VAL(c);
    return 0;
}

/*
 * Send `sel` to the receiver sitting below `argc` arguments on the current
 * context's stack. A data slot answers at once; a method gets a new context.
 */
static int do_send(Vat *v, Value sel, int argc)
{
    Obj *ctx = OBJ(v->ctx);
    int64_t sp = INT_VAL(ctx->f[C_SP]);
    Value recv = ctx->f[sp - argc - 1];
    Lookup lk;
    if (!vat_lookup(v, recv, sel, &lk)) {
        /* M1 hooks method synthesis in here. */
        char what[96];
        vat_describe(v, recv, what, sizeof what);
        return vat_error(v, "'%s' is not understood by %s", sym_text(sel),
                         what);
    }
    if (lk.kind == LK_WRITE) {
        OBJ(lk.holder)->f[1 + lk.index] = ctx->f[sp - 1];
        ctx->f[C_SP] = MK_INT(sp - 1); /* the receiver stays as the result */
        return 0;
    }
    if (is_type(lk.value, T_METHOD))
        return activate(v, lk.value, argc);
    if (argc != 0)
        return vat_error(v, "'%s' is a data slot and takes no arguments",
                         sym_text(sel));
    ctx->f[sp - 1] = lk.value;
    return 0;
}

int vat_start(Vat *v, Value method)
{
    v->ctx = V_NIL;
    PUSH(v->lobby);
    PUSH(method);
    Obj *c = vat_new_context(v);
    POPN(2);
    if (!c)
        return -1;
    v->ctx = VAL(c);
    return 0;
}

SkepStatus skep_begin_print(SkepVat *v)
{
    Lookup lk;
    Value recv = v->result;
    if (!vat_lookup(v, recv, v->wk[WK_SYM_PRINTSTRING], &lk) ||
        lk.kind != LK_READ) {
        vat_error(v, "the result does not understand printString");
        v->trace[0] = 0;
        return SKEP_ERROR;
    }
    if (!is_type(lk.value, T_METHOD)) {
        v->result = lk.value;
        return SKEP_DONE;
    }
    v->ctx = V_NIL;
    PUSH(recv);
    PUSH(lk.value);
    Obj *c = vat_new_context(v);
    POPN(2);
    if (!c)
        return SKEP_ERROR;
    v->ctx = VAL(c);
    return SKEP_YIELD;
}

SkepStatus skep_run(SkepVat *v, int64_t fuel)
{
    if (v->ctx == V_NIL)
        return SKEP_DONE;

    Obj *ctx, *meth;
    Value *f, *lits;
    const uint8_t *code;
    int64_t pc, sp;

#define LOAD()                                             \
    do {                                                   \
        ctx = OBJ(v->ctx);                                 \
        f = ctx->f;                                        \
        meth = OBJ(f[C_METHOD]);                           \
        code = (const uint8_t *)bytes_ptr(OBJ(meth->f[M_CODE])); \
        lits = OBJ(meth->f[M_LITS])->f;                    \
        pc = INT_VAL(f[C_PC]);                             \
        sp = INT_VAL(f[C_SP]);                             \
    } while (0)
#define SAVE()               \
    do {                     \
        f[C_PC] = MK_INT(pc); \
        f[C_SP] = MK_INT(sp); \
    } while (0)
#define BASE_SP() \
    (C_FIXED + INT_VAL(meth->f[M_NARGS]) + INT_VAL(meth->f[M_NTEMPS]))

    LOAD();
    for (;;) {
        if (fuel-- <= 0) {
            SAVE();
            v->yield_count++;
            return SKEP_YIELD;
        }
        v->instr_count++;
        switch (code[pc++]) {
        case OP_PUSH_SELF:
            f[sp++] = f[C_SELF];
            break;
        case OP_PUSH_NIL:
            f[sp++] = V_NIL;
            break;
        case OP_PUSH_TRUE:
            f[sp++] = V_TRUE;
            break;
        case OP_PUSH_FALSE:
            f[sp++] = V_FALSE;
            break;
        case OP_PUSH_LIT:
            f[sp++] = lits[code[pc++]];
            break;
        case OP_PUSH_INT8:
            f[sp++] = MK_INT((int8_t)code[pc++]);
            break;
        case OP_PUSH_LOCAL:
            f[sp++] = f[C_FIXED + code[pc++]];
            break;
        case OP_STORE_LOCAL:
            f[C_FIXED + code[pc++]] = f[sp - 1];
            break;
        case OP_PUSH_OUTER: {
            int depth = code[pc++], i = code[pc++];
            Obj *c = ctx;
            while (depth--)
                c = OBJ(c->f[C_OUTER]);
            f[sp++] = c->f[C_FIXED + i];
            break;
        }
        case OP_STORE_OUTER: {
            int depth = code[pc++], i = code[pc++];
            Obj *c = ctx;
            while (depth--)
                c = OBJ(c->f[C_OUTER]);
            c->f[C_FIXED + i] = f[sp - 1];
            break;
        }
        case OP_POP:
            sp--;
            break;
        case OP_SEND: {
            Value sel = lits[code[pc++]];
            int argc = code[pc++];
            SAVE();
            if (do_send(v, sel, argc) < 0)
                goto error;
            LOAD();
            break;
        }
        case OP_PRIM: {
            int p = code[pc++], argc = code[pc++];
            SAVE();
            v->pbase = sp - argc - 1;
            v->pargc = argc;
            Value res = V_NIL;
            int r = skep_prims[p].fn(v, &res);
            if (r == PRIM_FAIL)
                goto error;
            LOAD();
            if (r == PRIM_OK) {
                sp -= argc;
                f[sp - 1] = res;
            } else if (r == PRIM_RESTART) {
                pc = 0;
                sp = BASE_SP();
            }
            /* PRIM_ACTIVATED: the primitive installed a new context. */
            break;
        }
        case OP_ASSIGN_SELF: {
            Value setter = lits[code[pc++]];
            Value name = lits[code[pc++]];
            int define = code[pc++];
            Value self = f[C_SELF];
            Lookup lk;
            vat_lookup(v, self, setter, &lk);
            if (lk.kind == LK_WRITE) {
                OBJ(lk.holder)->f[1 + lk.index] = f[sp - 1];
            } else if (lk.kind == LK_READ) {
                f[sp] = f[sp - 1];
                f[sp - 1] = self;
                sp++;
                SAVE();
                if (do_send(v, setter, 1) < 0)
                    goto error;
                LOAD();
            } else if (define && is_type(self, T_SLOTS)) {
                SAVE();
                obj_set_slot(v, self, name, SLOT_ASSIGNABLE, f[sp - 1]);
                LOAD();
            } else {
                SAVE();
                vat_error(v,
                          "cannot assign to '%s': it is not a variable or "
                          "an assignable slot",
                          sym_text(name));
                goto error;
            }
            break;
        }
        case OP_MAKE_OBJECT: {
            int k = code[pc++];
            int64_t n = MAP_N(OBJ(lits[k]));
            SAVE();
            Obj *o = vat_alloc_values(v, T_SLOTS, (size_t)(1 + n));
            LOAD();
            o->f[0] = lits[k];
            for (int64_t i = 0; i < n; i++)
                o->f[1 + i] = f[sp - n + i];
            sp -= n;
            f[sp++] = VAL(o);
            break;
        }
        case OP_MAKE_ARRAY: {
            int n = code[pc++];
            SAVE();
            Obj *o = vat_alloc_values(v, T_ARRAY, (size_t)n);
            LOAD();
            for (int i = 0; i < n; i++)
                o->f[i] = f[sp - n + i];
            sp -= n;
            f[sp++] = VAL(o);
            break;
        }
        case OP_MAKE_BLOCK: {
            int k = code[pc++];
            SAVE();
            Obj *b = vat_alloc_values(v, T_BLOCK, B_SIZE);
            LOAD();
            b->f[B_METHOD] = lits[k];
            b->f[B_OUTER] = v->ctx;
            b->f[B_HOME] = f[C_HOME] != V_NIL ? f[C_HOME] : v->ctx;
            b->f[B_SELF] = f[C_SELF];
            f[sp++] = VAL(b);
            break;
        }
        case OP_RETURN:
        case OP_RETURN_SELF: {
            Value res = code[pc - 1] == OP_RETURN ? f[sp - 1] : f[C_SELF];
            Value sender = f[C_SENDER];
            /* A finished context keeps its variables, which blocks may
             * still use, but lets go of everything else. */
            f[C_PC] = MK_INT(-1);
            f[C_SP] = MK_INT(BASE_SP());
            f[C_SENDER] = V_NIL;
            if (sender == V_NIL) {
                v->result = res;
                v->ctx = V_NIL;
                return SKEP_DONE;
            }
            v->ctx = sender;
            LOAD();
            f[sp++] = res;
            break;
        }
        case OP_NLR: {
            Value res = f[sp - 1];
            Value home = f[C_HOME];
            Value c;
            SAVE();
            if (home == V_NIL || INT_VAL(OBJ(home)->f[C_PC]) < 0) {
                vat_error(v, "a block tried to return from a method that "
                             "has already returned");
                goto error;
            }
            for (c = v->ctx; c != V_NIL && c != home; c = OBJ(c)->f[C_SENDER])
                ;
            if (c == V_NIL) {
                vat_error(v, "a block tried to return from a method that "
                             "is not on its call chain");
                goto error;
            }
            for (c = v->ctx; c != home;) {
                Obj *o = OBJ(c);
                c = o->f[C_SENDER];
                o->f[C_PC] = MK_INT(-1);
                o->f[C_SENDER] = V_NIL;
            }
            Value target = OBJ(home)->f[C_SENDER];
            OBJ(home)->f[C_PC] = MK_INT(-1);
            OBJ(home)->f[C_SENDER] = V_NIL;
            if (target == V_NIL) {
                v->result = res;
                v->ctx = V_NIL;
                return SKEP_DONE;
            }
            v->ctx = target;
            LOAD();
            f[sp++] = res;
            break;
        }
        default:
            SAVE();
            vat_error(v, "bad bytecode %d", code[pc - 1]);
            goto error;
        }
    }

error:
    build_trace(v);
    v->ctx = V_NIL;
    v->nstack = 0;
    return SKEP_ERROR;
}

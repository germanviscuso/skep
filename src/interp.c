/*
 * interp.c - the bytecode interpreter.
 *
 * The interpreter is stackless with respect to the C stack: a send never
 * recurses in C. Each activation is a context object in the vat's heap, and
 * the interpreter's whole state is the pointer to the current one. That is
 * what lets vat_run stop when fuel runs out and pick up again later, and it
 * is what will let a vat be snapshotted, suspended while a method is being
 * synthesised, or moved to another machine.
 *
 * Any instruction that can allocate first writes pc and sp back into the
 * context (SAVE), and reloads its cached pointers afterwards (LOAD), because
 * the collector moves objects.
 */
#include "vm.h"

#include <string.h>

#include <stdarg.h>
#include <stdio.h>

#define MAX_CONTEXT_DEPTH 100000

/*
 * An error message exists in two forms. `err` is for people. `err_plain`
 * leaves out every value the program was working with, and is the form that
 * may be shown to a model (see the synthesiser in the kernel).
 *
 * Text that differs between the two is written as
 *     \001 plain \002 full \003
 * by vat_describe and by the error: primitive. Everything else is the same
 * in both.
 */
int vat_error(Vat *v, const char *fmt, ...)
{
    char both[1100];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(both, sizeof both, fmt, ap);
    va_end(ap);
    size_t f = 0, p = 0, k = 0;
    int part = 0; /* 0 shared, 1 plain only, 2 full only */
    const char *s = both;
    if (*s == '\004')
        for (s++; *s && *s++ != '\005';)
            if (k + 1 < sizeof v->err_kind)
                v->err_kind[k++] = s[-1];
    v->err_kind[k] = 0;
    if (!k)
        strcpy(v->err_kind, "error");
    for (; *s; s++) {
        if (*s >= 1 && *s <= 3) {
            part = *s == 3 ? 0 : *s;
            continue;
        }
        if (part != 1 && f + 1 < sizeof v->err)
            v->err[f++] = *s;
        if (part != 2 && p + 1 < sizeof v->err_plain)
            v->err_plain[p++] = *s;
    }
    v->err[f] = 0;
    v->err_plain[p] = 0;
    return -1;
}

static const char *sym_text(Value s)
{
    return is_type(s, T_SYMBOL) ? bytes_ptr(OBJ(s)) : "?";
}

/*
 * Whether the turn an error has just stopped is to be kept as a halted turn
 * (debug.c). The vat must be one that halts, or the turn one that asked to
 * pause, with room for another. A turn
 * the host started is kept only if the error happened beneath its first
 * context: a statement that fails on the spot has nothing in it to look at
 * and can be given again. A message from another vat that was refused is not
 * kept: nothing here went wrong, and who sent it could fill this vat with them.
 */
int vat_keeps_turn(Vat *v)
{
    if ((!v->halts && v->halt_kind != HALT_BY_PAUSE) || v->ctx == V_NIL)
        return 0;
    /* Not inside an attempt: the turn fails, and the attempt is undone
     * with it (environment.c). A turn set aside with an attempt open would
     * leave the vat to run its other turns inside that attempt. */
    if (v->attempt != V_NIL)
        return 0;
    if (v->halted != V_NIL && obj_size(OBJ(v->halted)) >= MAX_HALTED)
        return 0;
    if (v->turn_queued && !strcmp(v->err_kind, "refused")) {
        Value c = v->ctx;
        while (OBJ(c)->f[C_SENDER] != V_NIL)
            c = OBJ(c)->f[C_SENDER];
        if (OBJ(c)->f[C_METHOD] == v->wk[WK_ARRIVED])
            return 0;
    }
    return v->turn_queued || v->turn_extra != V_NIL ||
           OBJ(v->ctx)->f[C_SENDER] != V_NIL;
}

void vat_build_trace(Vat *v)
{
    size_t used = 0;
    int shown = 0;
    v->trace[0] = 0;
    if (v->prim_method != V_NIL) {
        /* The method was run without a context; show it all the same. */
        int w = snprintf(v->trace, sizeof v->trace, "  in %s\n",
                         sym_text(OBJ(v->prim_method)->f[M_NAME]));
        used = w > 0 ? (size_t)w : 0;
        v->prim_method = V_NIL;
    }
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

/* A method's caches are made when it first runs in a vat; until then it
 * holds only how many send sites it has. Every context is made here, so a
 * send always finds its method's caches in place. */
static void make_caches(Vat *v)
{
    int64_t note = INT_VAL(OBJ(ST(0))->f[M_CACHES]);
    size_t sites = (size_t)(note & 255);
    if (!is_shared(v, ST(0))) {
        Obj *made = vat_alloc_values(v, T_ARRAY, sites * IC_WORDS);
        OBJ(ST(0))->f[M_CACHES] = VAL(made);
        return;
    }
    /* A method every vat runs cannot hold this vat's caches. They go in
     * the vat's own table, under the method's number. */
    int64_t number = note >> 8;
    if (v->method_caches == V_NIL) {
        Obj *all = vat_alloc_values(
            v, T_ARRAY, (size_t)v->env->kernel->nmethods);
        v->method_caches = VAL(all);
    }
    if (OBJ(v->method_caches)->f[number - 1] == V_NIL) {
        Obj *made = vat_alloc_values(v, T_ARRAY, sites * IC_WORDS);
        OBJ(v->method_caches)->f[number - 1] = VAL(made);
    }
}

#define SHARED_NUMBER(note) (INT_VAL(note) >> 8)

Obj *vat_new_context(Vat *v)
{
    Value note = OBJ(ST(0))->f[M_CACHES];
    if (IS_INT(note) &&
        (!is_shared(v, ST(0)) || v->method_caches == V_NIL ||
         OBJ(v->method_caches)->f[SHARED_NUMBER(note) - 1] == V_NIL))
        make_caches(v);
    Obj *m = OBJ(ST(0));
    int64_t nargs = INT_VAL(m->f[M_NARGS]);
    int64_t ntemps = INT_VAL(m->f[M_NTEMPS]);
    int64_t maxstack = INT_VAL(m->f[M_MAXSTACK]);
    int64_t depth = v->ctx == V_NIL ? 0 : INT_VAL(OBJ(v->ctx)->f[C_DEPTH]) + 1;
    if (depth > MAX_CONTEXT_DEPTH) {
        vat_error(v, KIND("limit") "call depth exceeded %d (runaway recursion?)",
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
    note = OBJ(ST(0))->f[M_CACHES];
    c->f[C_CACHES] = IS_INT(note)
                         ? OBJ(v->method_caches)->f[SHARED_NUMBER(note) - 1]
                         : note;
    return c;
}

static int do_send(Vat *v, Value sel, int argc, int site);

/*
 * A send that cannot go ahead, because nothing answers the selector or
 * because the method found is declared but not written, is handed to the
 * receiver itself: the send in progress becomes
 *
 *     receiver notUnderstood: selector with: {arguments}
 *     receiver unwritten: method with: {arguments}
 *
 * and whatever that answers is the value of the original send. The handler
 * is found by ordinary lookup, so an object opts in by defining it. Returns
 * 1, having changed nothing, when the receiver has no handler.
 *
 * A handler for a message that was not understood may refuse it
 * (vat_refuse), and the send then fails just as it would have with no
 * handler. For that the handler's context remembers how it came to be.
 */
enum { TRAP_SEND = 1, TRAP_PERFORM, TRAP_PERFORM_SENT };

/* After a send of notUnderstood:with: from a context at `depth`: if it
 * started a method of that name, note in its context what was trapped. A
 * method's context has no use for C_OUTER, which is where the note goes:
 * `count` arguments were on the caller's stack, in the way `kind` says. */
static void mark_handler(Vat *v, int64_t depth, int64_t count, int kind)
{
    Obj *c = OBJ(v->ctx);
    Obj *m = OBJ(c->f[C_METHOD]);
    if (INT_VAL(c->f[C_DEPTH]) != depth + 1 ||
        m->f[M_NAME] != v->wk[WK_SYM_NOT_UNDERSTOOD] ||
        (INT_VAL(m->f[M_FLAGS]) & METHOD_BLOCK))
        return;
    c->f[C_OUTER] = MK_INT(count * 4 + kind);
}

static int trap(Vat *v, int handler, Value what, int argc)
{
    Obj *ctx = OBJ(v->ctx);
    int64_t sp = INT_VAL(ctx->f[C_SP]);
    int64_t depth = INT_VAL(ctx->f[C_DEPTH]);
    Lookup lk;
    if (v->trapping ||
        !vat_lookup(v, ctx->f[sp - argc - 1], v->wk[handler], &lk))
        return 1;
    PUSH(what);
    Obj *args = vat_alloc_values(v, T_ARRAY, (size_t)argc);
    ctx = OBJ(v->ctx);
    for (int i = 0; i < argc; i++)
        args->f[i] = ctx->f[sp - argc + i];
    /* Every context has room for two words more than its code needs. */
    ctx->f[sp - argc] = ST(0);
    ctx->f[sp - argc + 1] = VAL(args);
    ctx->f[C_SP] = MK_INT(sp - argc + 2);
    POPN(1);
    v->trapping = 1; /* a handler that is itself unwritten is not asked */
    int r = do_send(v, v->wk[handler], 2, IC_NO_SITE);
    v->trapping = 0;
    if (r < 0)
        v->fail_dirty = 1; /* the original send can no longer be run again */
    else if (handler == WK_SYM_NOT_UNDERSTOOD)
        mark_handler(v, depth, argc, TRAP_SEND);
    return r < 0 ? -1 : 0;
}

static int not_understood(Vat *v, Value sel, Value recv)
{
    char what[96];
    vat_describe(v, recv, what, sizeof what);
    /* The object behind a far reference or a promise may well understand
     * the message; it just cannot be asked this way. */
    int remote = is_type(recv, T_FAR) || is_type(recv, T_PROMISE);
    return vat_error(v, KIND("notUnderstood") "'%s' is not understood by %s%s", sym_text(sel), what,
                     remote ? "; send to it with <-" : "");
}

static int unwritten_error(Vat *v, Value method, Value recv)
{
    char what[96];
    vat_describe(v, recv, what, sizeof what);
    return vat_error(v,
                     "'%s' is declared but not written, and %s has no way "
                     "to write it",
                     sym_text(OBJ(method)->f[M_NAME]), what);
}

/* Run `method` with the receiver and arguments on the caller's stack. */
static int activate(Vat *v, Value method, int argc)
{
    Obj *m = OBJ(method);
    if (INT_VAL(m->f[M_NARGS]) != argc)
        return vat_error(v, KIND("argument") "'%s' takes %d argument(s), not %d",
                         sym_text(m->f[M_NAME]), (int)INT_VAL(m->f[M_NARGS]),
                         argc);
    Obj *caller = OBJ(v->ctx);
    int64_t sp = INT_VAL(caller->f[C_SP]);

    if (INT_VAL(m->f[M_FLAGS]) & METHOD_UNWRITTEN) {
        int t = trap(v, WK_SYM_UNWRITTEN, method, argc);
        if (t <= 0)
            return t;
        return unwritten_error(v, method, caller->f[sp - argc - 1]);
    }

    /*
     * A method that does nothing but pass its receiver and arguments to a
     * primitive is run without a context of its own: the primitive works
     * directly on the caller's stack. Most of the kernel is such methods.
     */
    if (m->f[M_PRIM] != V_NIL) {
        v->pbase = sp - argc - 1;
        v->pargc = argc;
        v->prim_method = method;
        Value res = V_NIL;
        int r = skep_prims[INT_VAL(m->f[M_PRIM])].fn(v, &res);
        if (v->locked)
            vat_looked(v);
        if (r == PRIM_FAIL)
            return -1;
        v->prim_method = V_NIL;
        if (r == PRIM_OK) {
            caller = OBJ(v->ctx);
            caller->f[sp - argc - 1] = res;
            caller->f[C_SP] = MK_INT(sp - argc);
        }
        return 0; /* PRIM_ACTIVATED: a new context is already in place */
    }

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

/* Finish a send once the slot is known: `holder` slot `index`. */
static int finish_read(Vat *v, Value sel, Value holder, int64_t index,
                       int argc)
{
    Value value = OBJ(holder)->f[1 + index];
    if (is_type(value, T_METHOD))
        return activate(v, value, argc);
    if (argc != 0)
        return vat_error(v, KIND("argument") "'%s' is a data slot and takes no arguments",
                         sym_text(sel));
    Obj *ctx = OBJ(v->ctx);
    ctx->f[INT_VAL(ctx->f[C_SP]) - 1] = value;
    return 0;
}

static void finish_write(Vat *v, Value holder, int64_t index)
{
    Obj *ctx = OBJ(v->ctx);
    int64_t sp = INT_VAL(ctx->f[C_SP]);
    OBJ(holder)->f[1 + index] = ctx->f[sp - 1];
    ctx->f[C_SP] = MK_INT(sp - 1); /* the receiver stays as the result */
}

/*
 * Send `sel` to the receiver sitting below `argc` arguments on the current
 * context's stack. A data slot answers at once; a method gets a new context.
 * `site` is the send's inline cache, or IC_NO_SITE.
 */
static int do_send(Vat *v, Value sel, int argc, int site)
{
    Obj *ctx = OBJ(v->ctx);
    int64_t sp = INT_VAL(ctx->f[C_SP]);
    Value recv = ctx->f[sp - argc - 1];
    Value *ic = NULL;
    v->send_count++;

    if (site != IC_NO_SITE) {
        ic = &OBJ(ctx->f[C_CACHES])->f[site * IC_WORDS];
        if (ic[IC_EPOCH] == MK_INT(v->epoch)) {
            int own = is_type(recv, T_SLOTS);
            Value key = own ? OBJ(recv)->f[0] : vat_behavior(v, recv);
            Value info = ic[IC_INFO];
            int64_t hop = IC_HOPIDX(info);
            if (key == ic[IC_KEY] &&
                (hop < 0 || OBJ(recv)->f[1 + hop] == ic[IC_HOP])) {
                int64_t index = IC_INDEX(info);
                v->ic_hits++;
                switch (IC_KIND(info)) {
                case IC_READ_OWN:
                    return finish_read(v, sel, recv, index, argc);
                case IC_READ_HELD:
                    return finish_read(v, sel, ic[IC_HOLDER], index, argc);
                case IC_WRITE_OWN:
                    finish_write(v, recv, index);
                    return 0;
                default:
                    finish_write(v, ic[IC_HOLDER], index);
                    return 0;
                }
            }
        }
    }

    Lookup lk;
    if (!vat_lookup(v, recv, sel, &lk)) {
        int t = trap(v, WK_SYM_NOT_UNDERSTOOD, sel, argc);
        if (t <= 0)
            return t;
        return not_understood(v, sel, recv);
    }

    /* Found before anything is cached, so a cached write never meets one. */
    if (lk.kind == LK_WRITE && is_shared(v, lk.holder))
        return vat_frozen(v);

    /* Writes to a parent slot change what later lookups find. */
    int reparent = lk.kind == LK_WRITE && (lk.flags & SLOT_PARENT);
    if (reparent)
        v->epoch++;

    if (ic && lk.key && !reparent) {
        int own = lk.holder == recv;
        int kind = lk.kind == LK_READ ? (own ? IC_READ_OWN : IC_READ_HELD)
                                      : (own ? IC_WRITE_OWN : IC_WRITE_HELD);
        ic[IC_KEY] = lk.key;
        ic[IC_HOP] = own ? V_NIL : lk.hopval;
        ic[IC_HOLDER] = own ? V_NIL : lk.holder;
        ic[IC_INFO] = IC_MK_INFO(kind, lk.index, own ? -1 : lk.hopidx);
        ic[IC_EPOCH] = MK_INT(v->epoch);
    }

    if (lk.kind == LK_WRITE) {
        finish_write(v, lk.holder, lk.index);
        return 0;
    }
    return finish_read(v, sel, lk.holder, lk.index, argc);
}

int vat_start(Vat *v, Value method)
{
    v->ctx = V_NIL;
    v->turn_used = 0;
    PUSH(v->lobby);
    PUSH(method);
    Obj *c = vat_new_context(v);
    POPN(2);
    if (!c)
        return -1;
    v->ctx = VAL(c);
    return 0;
}

/* The error that is being raised, as an object for whoever catches it:
 * pushed on the root stack, where the caller finds it at ST(0). */
static Obj *error_object(Vat *v)
{
    PUSH(str_new(v, v->err, strlen(v->err)));
    PUSH(str_new(v, v->trace, strlen(v->trace)));
    PUSH(str_new(v, v->err_plain, strlen(v->err_plain)));
    PUSH(sym_intern(v, v->err_kind, strlen(v->err_kind)));
    size_t n = obj_size(OBJ(v->wk[WK_ERROR_PROTO]));
    Obj *e = vat_alloc_values(v, T_SLOTS, n);
    memcpy(e->f, OBJ(v->wk[WK_ERROR_PROTO])->f, n * sizeof(Value));
    e->f[2] = ST(3); /* message */
    e->f[3] = ST(2); /* trace */
    e->f[4] = ST(1); /* summary */
    e->f[5] = ST(0); /* kind */
    POPN(4);
    PUSH(VAL(e));
    return e;
}

/* Whether a kind an error is asked for by is its own. "error" is the kind
 * of all: every error is one, whatever else it is. */
static int is_kind(const Vat *v, Value x)
{
    if (!is_type(x, T_SYMBOL))
        return 0;
    size_t n = bytes_len(OBJ(x));
    const char *s = bytes_ptr(OBJ(x));
    return (n == 5 && memcmp(s, "error", 5) == 0) ||
           (n == strlen(v->err_kind) && memcmp(s, v->err_kind, n) == 0);
}

/* Whether a context runs a method that catches this error: one that calls
 * _Protect, and if it has two arguments, only when the first is the
 * error's kind or an array with that in it. */
static int catches(const Vat *v, Obj *c)
{
    Obj *m = OBJ(c->f[C_METHOD]);
    if (!(INT_VAL(m->f[M_FLAGS]) & METHOD_PROTECTS))
        return 0;
    if (INT_VAL(m->f[M_NARGS]) != 2)
        return 1;
    Value kind = c->f[C_FIXED];
    if (!is_type(kind, T_ARRAY))
        return is_kind(v, kind);
    for (size_t i = 0; i < obj_size(OBJ(kind)); i++)
        if (is_kind(v, OBJ(kind)->f[i]))
            return 1;
    return 0;
}

/*
 * Errors can be caught. `aBlock onError: handler` runs aBlock; if an error
 * is raised before it finishes, everything it had started is abandoned and
 * the value of `handler value: anError` becomes the value of the onError:
 * send. Otherwise the error ends the turn, as it always did.
 *
 * onError: is an ordinary method in the kernel whose body starts with
 * _Protect. Catching is a walk up the context chain to the nearest context
 * running such a method. The contexts below it are marked finished, the way
 * a return marks them, so a block that outlives them cannot return into
 * them. The handler then runs as if the context that sent onError: had
 * called it. Returns 0, having changed nothing, if no one is catching.
 *
 * A method whose status is #provisional catches too, if no onError: is
 * nearer: an error that would leave it is offered to its receiver,
 *
 *     receiver provisional: selector failedWith: {arguments} because: anError
 *
 * and what that answers is the value of the send that ran the method. So
 * such a method behaves as if its body stood in an onError: of that shape,
 * and its source is still its own. The receiver opts in by having the
 * method, as with notUnderstood:with:; one that has none is passed by.
 * What the receiver does about it is not the VM's business.
 */

/* Is `c` the context of a provisional method whose receiver takes its
 * failures? Then `*taker` is the method that does. Nothing is allocated. */
static int offers_failure(Vat *v, Value c, Value *taker)
{
    Obj *m = OBJ(OBJ(c)->f[C_METHOD]);
    Lookup lk;
    if (m->f[M_STATUS] != v->wk[WK_SYM_PROVISIONAL] ||
        (INT_VAL(m->f[M_FLAGS]) & METHOD_BLOCK))
        return 0;
    if (!vat_lookup(v, OBJ(c)->f[C_SELF], v->wk[WK_SYM_PROVISIONAL_FAILED],
                    &lk) ||
        lk.kind != LK_READ || !is_type(lk.value, T_METHOD))
        return 0;
    m = OBJ(lk.value);
    if (INT_VAL(m->f[M_NARGS]) != 3 ||
        (INT_VAL(m->f[M_FLAGS]) & (METHOD_UNWRITTEN | METHOD_BLOCK)))
        return 0;
    *taker = lk.value;
    return 1;
}

static int catch_error(Vat *v)
{
    for (;;) {
        Value c = v->ctx;
        Value taker = V_NIL;
        while (c != V_NIL &&
               !catches(v, OBJ(c)) &&
               !offers_failure(v, c, &taker))
            c = OBJ(c)->f[C_SENDER];
        if (c == V_NIL || (taker == V_NIL && OBJ(c)->f[C_SENDER] == V_NIL))
            return 0;
        vat_build_trace(v);
        v->nstack = 0; /* roots left behind by whatever failed */

        if (taker != V_NIL) {
            /* The method's context is abandoned with all it had started,
             * and the receiver's method runs in its place: for the same
             * sender, which waits for a value, or for nobody if the
             * method was what the turn began with. */
            Obj *o = OBJ(c);
            Obj *m = OBJ(o->f[C_METHOD]);
            int64_t nargs = INT_VAL(m->f[M_NARGS]);
            PUSH(taker);         /* ST(4) once all are there */
            PUSH(o->f[C_SELF]);  /* ST(3) */
            PUSH(m->f[M_NAME]);  /* ST(2) */
            PUSH(c);             /* for its arguments: objects move */
            Obj *args = vat_alloc_values(v, T_ARRAY, (size_t)nargs);
            for (int64_t i = 0; i < nargs; i++)
                args->f[i] = OBJ(ST(0))->f[C_FIXED + i];
            c = ST(0);
            ST(0) = VAL(args);   /* ST(1) once the error is there */
            Value target = OBJ(c)->f[C_SENDER];
            for (Value x = v->ctx;;) {
                Obj *each = OBJ(x);
                Value next = each->f[C_SENDER];
                each->f[C_PC] = MK_INT(-1);
                each->f[C_SENDER] = V_NIL;
                if (x == c)
                    break;
                x = next;
            }
            v->ctx = target;
            v->fail_retry_pc = v->fail_retry_sp = -1;
            v->fail_base = v->fail_next = -1;
            if (target != V_NIL) {
                v->fail_base = INT_VAL(OBJ(target)->f[C_SP]);
                v->fail_next = INT_VAL(OBJ(target)->f[C_PC]);
            }
            Obj *e = error_object(v); /* ST(0) the error */
            if (!e) {
                v->nstack = 0;
                continue;
            }
            PUSH(ST(3)); /* the receiver */
            PUSH(ST(5)); /* the method that takes the failure */
            Obj *nc = vat_new_context(v);
            POPN(2);
            if (!nc) {
                v->nstack = 0;
                continue;
            }
            nc->f[C_FIXED] = ST(2);
            nc->f[C_FIXED + 1] = ST(1);
            nc->f[C_FIXED + 2] = ST(0);
            POPN(5);
            v->ctx = VAL(nc);
            v->err[0] = 0;
            v->trace[0] = 0;
            return 1;
        }

        Obj *cm = OBJ(OBJ(c)->f[C_METHOD]);
        Value handler = OBJ(c)->f[C_FIXED + (INT_VAL(cm->f[M_NARGS]) == 2)];
        Value target = OBJ(c)->f[C_SENDER];
        for (Value x = v->ctx;;) {
            Obj *o = OBJ(x);
            Value next = o->f[C_SENDER];
            o->f[C_PC] = MK_INT(-1);
            o->f[C_SENDER] = V_NIL;
            if (x == c)
                break;
            x = next;
        }
        v->ctx = target;
        /* From here an error is raised where onError: was sent. That
         * context has given up its receiver and arguments and waits for a
         * value, so going on means handing it one. */
        v->fail_retry_pc = v->fail_retry_sp = -1;
        v->fail_base = INT_VAL(OBJ(target)->f[C_SP]);
        v->fail_next = INT_VAL(OBJ(target)->f[C_PC]);
        if (!is_type(handler, T_BLOCK) ||
            INT_VAL(OBJ(OBJ(handler)->f[B_METHOD])->f[M_NARGS]) > 1) {
            vat_error(v, KIND("argument") "onError: needs a block that takes the error, or "
                         "nothing");
            continue;
        }

        PUSH(handler);
        Obj *e = error_object(v); /* ST(0) the error, ST(1) the handler */
        if (!e) {
            v->nstack = 0;
            continue;
        }
        PUSH(OBJ(ST(1))->f[B_SELF]);
        PUSH(OBJ(ST(2))->f[B_METHOD]);
        Obj *nc = vat_new_context(v);
        POPN(2);
        if (!nc) {
            v->nstack = 0;
            continue;
        }
        Obj *b = OBJ(ST(1));
        nc->f[C_OUTER] = b->f[B_OUTER];
        nc->f[C_HOME] = b->f[B_HOME];
        if (INT_VAL(OBJ(b->f[B_METHOD])->f[M_NARGS]) == 1)
            nc->f[C_FIXED] = ST(0);
        POPN(2);
        v->ctx = VAL(nc);
        v->err[0] = 0;
        v->trace[0] = 0;
        return 1;
    }
}

/*
 * `receiver _Perform: selector With: arguments`: a send whose selector is
 * chosen at run time. It always runs the method in a context of its own.
 */
int vat_perform(Vat *v, Value *res)
{
#define P_RECV (OBJ(v->ctx)->f[v->pbase])
#define P_ARG(i) (OBJ(v->ctx)->f[v->pbase + 1 + (i)])
    if (!is_type(P_ARG(0), T_SYMBOL) || !is_type(P_ARG(1), T_ARRAY)) {
        vat_error(v, KIND("argument") "perform needs a symbol and an array of arguments");
        return PRIM_FAIL;
    }
    int64_t n = (int64_t)obj_size(OBJ(P_ARG(1)));
    int handler = -1;
    Lookup lk;
    if (!vat_lookup(v, P_RECV, P_ARG(0), &lk)) {
        handler = WK_SYM_NOT_UNDERSTOOD;
    } else if (lk.kind == LK_WRITE) {
        if (n != 1) {
            vat_error(v, KIND("argument") "'%s' takes 1 argument(s), not %d",
                      sym_text(P_ARG(0)), (int)n);
            return PRIM_FAIL;
        }
        if (is_shared(v, lk.holder)) {
            vat_frozen(v);
            return PRIM_FAIL;
        }
        if (lk.flags & SLOT_PARENT)
            v->epoch++;
        OBJ(lk.holder)->f[1 + lk.index] = OBJ(P_ARG(1))->f[0];
        *res = P_RECV;
        return PRIM_OK;
    } else if (!is_type(lk.value, T_METHOD)) {
        if (n != 0) {
            vat_error(v, KIND("argument") "'%s' is a data slot and takes no arguments",
                      sym_text(P_ARG(0)));
            return PRIM_FAIL;
        }
        *res = lk.value;
        return PRIM_OK;
    } else if (INT_VAL(OBJ(lk.value)->f[M_NARGS]) != n) {
        vat_error(v, KIND("argument") "'%s' takes %d argument(s), not %d", sym_text(P_ARG(0)),
                  (int)INT_VAL(OBJ(lk.value)->f[M_NARGS]), (int)n);
        return PRIM_FAIL;
    } else if (INT_VAL(OBJ(lk.value)->f[M_FLAGS]) & METHOD_UNWRITTEN) {
        handler = WK_SYM_UNWRITTEN;
    }

    if (handler >= 0) {
        /* The stack already reads: receiver, selector, arguments. */
        Lookup h;
        if (v->trapping || !vat_lookup(v, P_RECV, v->wk[handler], &h)) {
            if (handler == WK_SYM_UNWRITTEN) {
                unwritten_error(v, lk.value, P_RECV);
            } else {
                not_understood(v, P_ARG(0), P_RECV);
            }
            return PRIM_FAIL;
        }
        if (handler == WK_SYM_UNWRITTEN)
            P_ARG(0) = lk.value;
        /* Reached through a method that only wraps this primitive, the
         * instruction to run again is that method's send; otherwise it is
         * the primitive's own. */
        int kind = v->prim_method != V_NIL ? TRAP_PERFORM_SENT : TRAP_PERFORM;
        int64_t depth = INT_VAL(OBJ(v->ctx)->f[C_DEPTH]);
        v->trapping = 1;
        int r = do_send(v, v->wk[handler], 2, IC_NO_SITE);
        v->trapping = 0;
        if (r < 0)
            return PRIM_FAIL;
        if (handler == WK_SYM_NOT_UNDERSTOOD)
            mark_handler(v, depth, 2, kind);
        return PRIM_ACTIVATED;
    }

    PUSH(P_RECV);
    PUSH(lk.value);
    Obj *c = vat_new_context(v);
    POPN(2);
    if (!c)
        return PRIM_FAIL;
    Obj *args = OBJ(P_ARG(1));
    for (int64_t i = 0; i < n; i++)
        c->f[C_FIXED + i] = args->f[i];
    OBJ(v->ctx)->f[C_SP] = MK_INT(v->pbase); /* pop receiver and arguments */
    v->ctx = VAL(c);
    return PRIM_ACTIVATED;
}

/*
 * For a primitive that is asked something which Skep code is to do: send
 * the same receiver and arguments, which are on the stack, another message,
 * whose answer is then the primitive's.
 */
int vat_instead(Vat *v, const char *sel, int argc)
{
    Value name = sym_intern(v, sel, strlen(sel));
    return do_send(v, name, argc, IC_NO_SITE) < 0 ? PRIM_FAIL : PRIM_ACTIVATED;
}

/*
 * `receiver _Refuse: selector With: arguments`: the error a message nobody
 * answers has always been. It is what a handler does with a message it
 * does not want after all.
 *
 * If the receiver is handling that very message for the VM, in the nearest
 * context that is handling one, the handler is abandoned and the error is
 * raised where the message was sent, with that context as the send left
 * it. So an onError: around the send, the trace, and running the send
 * again from a debugger are what they would be had no handler existed.
 * Anywhere else it is an ordinary error, raised here.
 */
int vat_refuse(Vat *v, Value *res)
{
    (void)res;
    Value recv = P_RECV, sel = P_ARG(0);
    Value shown = V_NIL; /* a method run without a context, for the trace */
    if (!is_type(sel, T_SYMBOL)) {
        vat_error(v, KIND("argument") "refuse needs the selector of the message");
        return PRIM_FAIL;
    }
    Value h = v->ctx;
    while (h != V_NIL) {
        Obj *o = OBJ(h);
        if (IS_INT(o->f[C_OUTER]) &&
            !(INT_VAL(OBJ(o->f[C_METHOD])->f[M_FLAGS]) & METHOD_BLOCK))
            break;
        h = o->f[C_SENDER];
    }
    if (h != V_NIL && OBJ(h)->f[C_SENDER] != V_NIL) {
        Obj *hc = OBJ(h);
        Obj *c = OBJ(hc->f[C_SENDER]);
        int64_t note = INT_VAL(hc->f[C_OUTER]);
        int kind = (int)(note & 3);
        int64_t count = note >> 2;
        Value args = hc->f[C_FIXED + 1];
        int64_t base = INT_VAL(c->f[C_SP]), pc = INT_VAL(c->f[C_PC]);
        int64_t words = kind == TRAP_SEND ? count + 1 : 3;
        int back = kind == TRAP_PERFORM ? 3 : 4; /* the instruction's length */
        /* The handler's own arguments say what was trapped. Code can have
         * changed them through a debugger, so they are checked. */
        int same = hc->f[C_SELF] == recv && hc->f[C_FIXED] == sel &&
                   pc >= back && base + words <= (int64_t)obj_size(c) &&
                   (kind != TRAP_SEND ||
                    (is_type(args, T_ARRAY) &&
                     (int64_t)obj_size(OBJ(args)) == count));
        if (same) {
            c->f[base] = recv;
            if (kind == TRAP_SEND) {
                for (int64_t i = 0; i < count; i++)
                    c->f[base + 1 + i] = OBJ(args)->f[i];
            } else {
                c->f[base + 1] = sel;
                c->f[base + 2] = args;
            }
            c->f[C_SP] = MK_INT(base + words);
            if (kind == TRAP_PERFORM_SENT) {
                /* The send was of a method that only wraps _Perform:With:
                 * and has no context. The trace named it; it still does. */
                Obj *cm = OBJ(c->f[C_METHOD]);
                const uint8_t *code =
                    (const uint8_t *)bytes_ptr(OBJ(cm->f[M_CODE]));
                Lookup wl;
                if (vat_lookup(v, recv, OBJ(cm->f[M_LITS])->f[code[pc - 3]],
                               &wl) &&
                    is_type(wl.value, T_METHOD))
                    shown = wl.value;
            }
            for (Value x = v->ctx;;) {
                Obj *o = OBJ(x);
                Value next = o->f[C_SENDER];
                o->f[C_PC] = MK_INT(-1);
                o->f[C_SENDER] = V_NIL;
                if (x == h)
                    break;
                x = next;
            }
            v->ctx = VAL(c);
            v->fail_retry_pc = pc - back;
            v->fail_retry_sp = base + words;
            v->fail_base = base;
            v->fail_next = pc;
            v->fail_set = 1;
            v->prim_method = shown; /* the trace starts there, not here */
        }
    }
    not_understood(v, sel, recv);
    return PRIM_FAIL;
#undef P_RECV
#undef P_ARG
}

/*
 * Run this vat's current turn. *fuelp is what the caller can spare; what is
 * left of it is written back, so that a scheduler can go on to another vat
 * within the same slice.
 */
SkepStatus vat_run(Vat *v, int64_t *fuelp)
{
    int64_t fuel = *fuelp;
#define LEAVE(status)    \
    do {                 \
        *fuelp = fuel;   \
        v->in_run = 0;   \
        return (status); \
    } while (0)

    v->in_run = 1;

    if (v->pending_error) {
        /* The host answered a request with an error. The context that
         * asked has nil where the reply would have gone. */
        v->pending_error = 0;
        strcpy(v->err_kind, "port"); /* its words may come from a file */
        v->fail_retry_pc = v->fail_retry_sp = -1;
        v->fail_base = INT_VAL(OBJ(v->ctx)->f[C_SP]) - 1;
        v->fail_next = INT_VAL(OBJ(v->ctx)->f[C_PC]);
        if (!catch_error(v)) {
            v->halt_kind = HALT_BY_ERROR;
            vat_build_trace(v);
            v->nstack = 0;
            if (vat_keeps_turn(v)) {
                v->halting = 1; /* the scheduler keeps the turn */
                LEAVE(SKEP_ERROR);
            }
            v->ctx = V_NIL;
            LEAVE(SKEP_ERROR);
        }
    }
    if (v->waiting)
        LEAVE(SKEP_WAIT);
    if (v->ctx == V_NIL)
        LEAVE(SKEP_DONE);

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
/* Before `goto error`: how the failed instruction could be run again (pc
 * and sp, or -1), and where a value would go and the context continue if
 * it were to go on as though the instruction had produced one. */
#define FAILED(retry_pc, retry_sp, base, next) \
    do {                                       \
        if (v->fail_set)                       \
            break; /* vat_refuse has said */   \
        v->fail_retry_pc = (retry_pc);         \
        v->fail_retry_sp = (retry_sp);         \
        v->fail_base = (base);                 \
        v->fail_next = (next);                 \
    } while (0)

/* Fuel is spent at safepoints only: sends and loop back-edges. Every tier
 * of execution can count those the same way, which per-bytecode counting
 * would not allow. */
#define YIELD()               \
    do {                      \
        SAVE();               \
        v->yield_count++;     \
        LEAVE(SKEP_YIELD);   \
    } while (0)

    LOAD();
run:
    for (;;) {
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
            if (fuel <= 0) {
                pc--; /* run this instruction again on resume */
                v->instr_count--;
                YIELD();
            }
            fuel--;
            Value sel = lits[code[pc]];
            int argc = code[pc + 1], site = code[pc + 2];
            pc += 3;
            SAVE();
            if (do_send(v, sel, argc, site) < 0) {
                FAILED(v->fail_dirty ? -1 : pc - 4, sp, sp - argc - 1, pc);
                goto error;
            }
            LOAD();
            if (v->waiting)
                LEAVE(SKEP_WAIT);
            if (v->alloc_bytes >= v->memory_due)
                goto memory;
            break;
        }
        case OP_JUMP:
            pc += 2 + ((code[pc] << 8) | code[pc + 1]);
            break;
        case OP_JUMP_BACK:
            pc += 2 - ((code[pc] << 8) | code[pc + 1]);
            fuel--;
            /* Before the fuel is looked at, or whether it is measured
             * here would depend on how the host slices the run. */
            if (v->alloc_bytes >= v->memory_due)
                goto memory;
            if (fuel <= 0)
                YIELD();
            break;
        case OP_JUMP_IF_TRUE:
        case OP_JUMP_IF_FALSE: {
            Value cond = f[--sp];
            int offset = (code[pc] << 8) | code[pc + 1];
            pc += 2;
            if (cond != V_TRUE && cond != V_FALSE) {
                char what[96];
                sp++; /* as it was, so that the test can be made again */
                pc -= 3;
                SAVE();
                vat_describe(v, cond, what, sizeof what);
                vat_error(v, KIND("argument") "a condition must be true or false, not %s",
                          what);
                FAILED(pc, sp, sp - 1, pc);
                goto error;
            }
            if ((cond == V_TRUE) == (code[pc - 3] == OP_JUMP_IF_TRUE))
                pc += offset;
            break;
        }
        case OP_PRIM: {
            int p = code[pc++], argc = code[pc++];
            SAVE();
            v->pbase = sp - argc - 1;
            v->pargc = argc;
            Value res = V_NIL;
            int r = skep_prims[p].fn(v, &res);
            if (v->locked)
                vat_looked(v);
            if (r == PRIM_FAIL) {
                FAILED(pc - 3, sp, sp - argc - 1, pc);
                goto error;
            }
            LOAD();
            if (r == PRIM_OK) {
                sp -= argc;
                f[sp - 1] = res;
            } else if (r == PRIM_RESTART) {
                pc = 0;
                sp = BASE_SP();
                if (--fuel <= 0)
                    YIELD();
            }
            /* PRIM_ACTIVATED: the primitive installed a new context. */
            if (v->waiting) {
                SAVE();
                LEAVE(SKEP_WAIT);
            }
            break;
        }
        case OP_ASSIGN_SELF: {
            Value setter = lits[code[pc++]];
            Value name = lits[code[pc++]];
            int define = code[pc++];
            Value self = f[C_SELF];
            Value map = is_type(self, T_SLOTS) ? OBJ(self)->f[0] : 0;
            int64_t known = map ? assigns_find(v, map, setter) : -1;
            if (known >= 0 && !is_shared(v, self)) {
                OBJ(self)->f[1 + known] = f[sp - 1];
                break;
            }
            Lookup lk;
            vat_lookup_assign(v, self, setter, &lk);
            if (lk.kind == LK_WRITE) {
                if (known < 0 && lk.holder == self && !(lk.flags & SLOT_PARENT))
                    assigns_keep(v, map, setter, lk.index);
                if (is_shared(v, lk.holder)) {
                    SAVE();
                    vat_frozen(v);
                    FAILED(pc - 4, sp, sp - 1, pc);
                    goto error;
                }
                if (lk.flags & SLOT_PARENT)
                    v->epoch++;
                OBJ(lk.holder)->f[1 + lk.index] = f[sp - 1];
            } else if (lk.kind == LK_READ) {
                f[sp] = f[sp - 1];
                f[sp - 1] = self;
                sp++;
                SAVE();
                if (do_send(v, setter, 1, IC_NO_SITE) < 0) {
                    if (v->fail_dirty || v->fail_set) {
                        FAILED(-1, -1, sp - 2, pc);
                    } else {
                        /* Take self out from under the value again. */
                        f = OBJ(v->ctx)->f;
                        f[sp - 2] = f[sp - 1];
                        f[C_SP] = MK_INT(sp - 1);
                        FAILED(pc - 4, sp - 1, sp - 2, pc);
                    }
                    goto error;
                }
                LOAD();
                if (v->waiting)
                    LEAVE(SKEP_WAIT);
            } else if (define && is_type(self, T_SLOTS)) {
                SAVE();
                if (!obj_set_slot(v, self, name, SLOT_ASSIGNABLE, f[sp - 1])) {
                    FAILED(pc - 4, sp, sp - 1, pc);
                    goto error;
                }
                LOAD();
            } else {
                SAVE();
                vat_error(v,
                          "cannot assign to '%s': it is not a variable or "
                          "an assignable slot",
                          sym_text(name));
                FAILED(pc - 4, sp, sp - 1, pc);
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
                LEAVE(SKEP_DONE);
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
                FAILED(-1, -1, -1, -1);
                goto error;
            }
            /* Out of an attempt there is no way but by keeping it or
             * undoing it: a block that returns past the method that
             * began one would leave it open. */
            Value began = v->attempt == V_NIL
                              ? V_NIL
                              : OBJ(v->attempt)->f[AT_CTX];
            for (c = v->ctx; c != V_NIL && c != home; c = OBJ(c)->f[C_SENDER])
                if (c == began) {
                    vat_error(v, KIND("attempt") "a block cannot return out of an attempt: "
                                 "the attempt is kept or undone first");
                    FAILED(-1, -1, -1, -1);
                    goto error;
                }
            if (c == V_NIL) {
                vat_error(v, "a block tried to return from a method that "
                             "is not on its call chain");
                FAILED(-1, -1, -1, -1);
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
                LEAVE(SKEP_DONE);
            }
            v->ctx = target;
            LOAD();
            f[sp++] = res;
            break;
        }
        default:
            SAVE();
            vat_error(v, "bad bytecode %d", code[pc - 1]);
            FAILED(-1, -1, -1, -1);
            goto error;
        }
    }

memory:
    /* The vat has allocated enough to be measured (environment.c). */
    SAVE();
    if (!vat_over_memory(v)) {
        LOAD();
        goto run;
    }
    vat_build_trace(v);
    v->halt_kind = HALT_BY_ERROR;
    v->nstack = 0;
    v->ctx = V_NIL;
    LEAVE(SKEP_ERROR);

error:
    if (v->own_retry) {
        /* Not an error: the vat has just taken its own copy of the
         * built-in objects, because this instruction changes one. Run
         * it again from the start. Everything has moved. */
        v->own_retry = 0;
        if (v->fail_retry_pc >= 0) {
            Obj *again = OBJ(v->ctx);
            again->f[C_PC] = MK_INT(v->fail_retry_pc);
            again->f[C_SP] = MK_INT(v->fail_retry_sp);
            v->fail_dirty = 0;
            v->fail_set = 0;
            LOAD();
            goto run;
        }
        vat_error(v, KIND("shared") "this vat took its own copy of the built-in objects "
                     "for a change that cannot be made from here; make it "
                     "again");
    }
    v->fail_dirty = 0;
    v->fail_set = 0;
    /* A halt is not an error to be handled: it stops the turn where it is,
     * whoever is catching errors. */
    if (!v->halt_request && catch_error(v)) {
        LOAD();
        goto run;
    }
    v->halt_kind = v->halt_request == 2   ? HALT_BY_PAUSE
                   : v->halt_request ? HALT_BY_HALT
                                     : HALT_BY_ERROR;
    v->halt_request = 0;
    vat_build_trace(v);
    v->nstack = 0;
    if (vat_keeps_turn(v)) {
        v->halting = 1; /* the scheduler keeps the turn (debug.c) */
        LEAVE(SKEP_ERROR);
    }
    v->ctx = V_NIL;
    LEAVE(SKEP_ERROR);
}

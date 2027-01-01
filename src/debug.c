/*
 * debug.c - looking at a halted turn and taking it up again.
 *
 * A vat that halts keeps a turn that an error stopped: the scheduler makes
 * a halted turn of it (environment.c). Because a turn's whole state is its
 * chain of contexts in the heap, keeping it costs a pointer, and nothing about
 * it has to be reconstructed. This file is what Skep code can then do with it.
 *
 * Looking. A context is a value with the behaviour of `traits context`:
 * its receiver, selector, source, the names and values of its variables,
 * and its sender. Only the holder of a halted turn is ever handed one.
 *
 * Going on. Each way of going on makes the halted turn's contexts the
 * running ones, in place of the contexts of the turn that asked. That is a
 * change of v->ctx and nothing more: no primitive here runs the
 * interpreter. The turn that asked is over; it carries on as the halted
 * turn, and when it ends its outcome goes both to whoever was waiting for
 * the turn that asked and to whoever has been waiting for the halted one.
 *
 *   retry             run the instruction that failed again
 *   proceed: x        go on as if the expression that failed had answered x
 *   restart: ctx      send the message that made ctx again, looked up afresh
 *   return: x from: ctx   go on as if ctx had answered x
 *
 * The first two need the top context as the failure left it, which the
 * interpreter records (FAILED in interp.c); the other two need nothing but
 * the contexts.
 */
#include "vm.h"

#include <string.h>

#define P_RECV (OBJ(v->ctx)->f[v->pbase])
#define P_ARG(i) (OBJ(v->ctx)->f[v->pbase + 1 + (i)])

static int fail(Vat *v, const char *msg)
{
    /* What a primitive refuses is an argument, unless it says otherwise. */
    vat_error(v, *msg == '\004' ? "%s" : KIND("argument") "%s", msg);
    return PRIM_FAIL;
}

static Value intern(Vat *v, const char *s) { return sym_intern(v, s, strlen(s)); }

/* -------------------------------------------------------------- contexts */

static Obj *context(Vat *v, Value x)
{
    if (!is_type(x, T_CONTEXT)) {
        vat_error(v, "not a context");
        return NULL;
    }
    return OBJ(x);
}

static int64_t locals_of(Obj *c)
{
    Obj *m = OBJ(c->f[C_METHOD]);
    return INT_VAL(m->f[M_NARGS]) + INT_VAL(m->f[M_NTEMPS]);
}

int ctx_sender_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    *res = c->f[C_SENDER];
    return PRIM_OK;
}

int ctx_receiver_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    *res = c->f[C_SELF];
    return PRIM_OK;
}

int ctx_selector_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    *res = OBJ(c->f[C_METHOD])->f[M_NAME];
    return PRIM_OK;
}

int ctx_is_block_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    *res = INT_VAL(OBJ(c->f[C_METHOD])->f[M_FLAGS]) & METHOD_BLOCK ? V_TRUE
                                                                  : V_FALSE;
    return PRIM_OK;
}

int ctx_finished_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    *res = INT_VAL(c->f[C_PC]) < 0 ? V_TRUE : V_FALSE;
    return PRIM_OK;
}

int ctx_source_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    *res = method_source(v, c->f[C_METHOD]);
    return PRIM_OK;
}

/* The names of its arguments and temporaries, in the order of their
 * places. A place the compiler made for itself has nil. A copy, because
 * the method's own array must not be written. */
int ctx_names_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    size_t n = (size_t)locals_of(c);
    Obj *copy = vat_alloc_values(v, T_ARRAY, n);
    Value names = OBJ(OBJ(P_RECV)->f[C_METHOD])->f[M_NAMES];
    if (is_type(names, T_ARRAY))
        for (size_t i = 0; i < n && i < obj_size(OBJ(names)); i++)
            copy->f[i] = OBJ(names)->f[i];
    *res = VAL(copy);
    return PRIM_OK;
}

int ctx_arguments_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    size_t n = (size_t)INT_VAL(OBJ(c->f[C_METHOD])->f[M_NARGS]);
    Obj *copy = vat_alloc_values(v, T_ARRAY, n);
    c = OBJ(P_RECV);
    for (size_t i = 0; i < n; i++)
        copy->f[i] = c->f[C_FIXED + i];
    *res = VAL(copy);
    return PRIM_OK;
}

/* `aContext _CtxLocal: index`, counting arguments and then temporaries
 * from 1. */
int ctx_local_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    if (!IS_INT(P_ARG(0)) || INT_VAL(P_ARG(0)) < 1 ||
        INT_VAL(P_ARG(0)) > locals_of(c))
        return fail(v, "this context has no variable at that place");
    *res = c->f[C_FIXED + INT_VAL(P_ARG(0)) - 1];
    return PRIM_OK;
}

int ctx_set_local_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    if (!IS_INT(P_ARG(0)) || INT_VAL(P_ARG(0)) < 1 ||
        INT_VAL(P_ARG(0)) > locals_of(c))
        return fail(v, "this context has no variable at that place");
    c->f[C_FIXED + INT_VAL(P_ARG(0)) - 1] = P_ARG(1);
    *res = P_ARG(1);
    return PRIM_OK;
}

/*
 * What follows shows a context as the VM has it: where in its method's
 * code it stands, the code and literals there, and its evaluation stack.
 * Nothing here interprets them. Working out what a context is about to do
 * is done in Skep (traits context in the kernel), from these and from
 * `_Opcodes`, which is the VM's own account of its instructions.
 */

/* The index, from 0, of the instruction it will run next; -1 if finished. */
int ctx_pc_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    *res = c->f[C_PC];
    return PRIM_OK;
}

/* How many contexts are beneath it. */
int ctx_depth_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    *res = c->f[C_DEPTH];
    return PRIM_OK;
}

/* `aContext _CtxCodeAt: index`: a byte of its method's code, or nil past
 * either end. */
int ctx_code_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    Obj *code = OBJ(OBJ(c->f[C_METHOD])->f[M_CODE]);
    *res = V_NIL;
    if (IS_INT(P_ARG(0)) && INT_VAL(P_ARG(0)) >= 0 &&
        (size_t)INT_VAL(P_ARG(0)) < bytes_len(code))
        *res = MK_INT((uint8_t)bytes_ptr(code)[INT_VAL(P_ARG(0))]);
    return PRIM_OK;
}

/* `aContext _CtxLiteralAt: index`: a literal of its method, when it is a
 * number, a string or a symbol; nil for anything else, which is the
 * compiler's own material. */
int ctx_literal_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    Obj *lits = OBJ(OBJ(c->f[C_METHOD])->f[M_LITS]);
    *res = V_NIL;
    if (IS_INT(P_ARG(0)) && INT_VAL(P_ARG(0)) >= 0 &&
        (size_t)INT_VAL(P_ARG(0)) < obj_size(lits)) {
        Value x = lits->f[INT_VAL(P_ARG(0))];
        if (IS_INT(x) || is_type(x, T_SYMBOL) || is_type(x, T_STRING) ||
            is_type(x, T_FLOAT) || is_type(x, T_LARGE))
            *res = x;
    }
    return PRIM_OK;
}

/* `aContext _CtxStackAt: n`: the nth value from the top of its evaluation
 * stack, counting from 1; nil when it holds fewer. */
int ctx_stack_prim(Vat *v, Value *res)
{
    Obj *c = context(v, P_RECV);
    if (!c)
        return PRIM_FAIL;
    int64_t sp = INT_VAL(c->f[C_SP]), base = C_FIXED + locals_of(c);
    *res = V_NIL;
    if (IS_INT(P_ARG(0)) && INT_VAL(P_ARG(0)) >= 1 &&
        sp - INT_VAL(P_ARG(0)) >= base)
        *res = c->f[sp - INT_VAL(P_ARG(0))];
    return PRIM_OK;
}

/*
 * `_Opcodes`: the VM's instructions, in the order of their numbers, each
 * as { name. length in bytes }. The table must follow the enum in vm.h.
 */
static const struct {
    const char *name;
    int length;
} opcodes[] = {
    {"pushSelf", 1},   {"pushNil", 1},    {"pushTrue", 1},
    {"pushFalse", 1},  {"pushLiteral", 2}, {"pushInt", 2},
    {"pushLocal", 2},  {"storeLocal", 2}, {"pushOuter", 3},
    {"storeOuter", 3}, {"pop", 1},        {"send", 4},
    {"primitive", 3},  {"assignSelf", 4}, {"makeObject", 2},
    {"makeArray", 2},  {"makeBlock", 2},  {"return", 1},
    {"returnSelf", 1}, {"returnHome", 1}, {"jump", 3},
    {"jumpBack", 3},   {"jumpIfTrue", 3}, {"jumpIfFalse", 3},
};
typedef char opcodes_match_the_enum
    [sizeof opcodes / sizeof opcodes[0] == OP_JUMP_IF_FALSE + 1 ? 1 : -1];

/*
 * `_Primitives`: the VM's primitives in the order of their numbers, each
 * as { name. how many arguments }. With `_Opcodes` this is what a compiler
 * outside the VM needs to know of it, and what a listing of code needs to
 * say which primitive an instruction calls.
 */
int primitives_prim(Vat *v, Value *res)
{
    PUSH(VAL(vat_alloc_values(v, T_ARRAY, (size_t)skep_nprims)));
    for (int i = 0; i < skep_nprims; i++) {
        PUSH(intern(v, skep_prims[i].name));
        Obj *pair = vat_alloc_values(v, T_ARRAY, 2);
        pair->f[0] = ST(0);
        pair->f[1] = MK_INT(skep_prims[i].argc);
        POPN(1);
        OBJ(ST(0))->f[i] = VAL(pair);
    }
    *res = ST(0);
    POPN(1);
    return PRIM_OK;
}

int opcode_length(int op)
{
    return op >= 0 && op <= OP_JUMP_IF_FALSE ? opcodes[op].length : 0;
}

const char *opcode_name(int op)
{
    return op >= 0 && op <= OP_JUMP_IF_FALSE ? opcodes[op].name : NULL;
}

int opcodes_prim(Vat *v, Value *res)
{
    size_t n = sizeof opcodes / sizeof opcodes[0];
    PUSH(VAL(vat_alloc_values(v, T_ARRAY, n)));
    for (size_t i = 0; i < n; i++) {
        PUSH(intern(v, opcodes[i].name));
        Obj *pair = vat_alloc_values(v, T_ARRAY, 2);
        pair->f[0] = ST(0);
        pair->f[1] = MK_INT(opcodes[i].length);
        POPN(1);
        OBJ(ST(0))->f[i] = VAL(pair);
    }
    *res = ST(0);
    POPN(1);
    return PRIM_OK;
}

/* ---------------------------------------------------------- halted turns */

static Obj *halted(Vat *v, Value x)
{
    if (!is_type(x, T_HALT) ||
        INT_VAL(OBJ(x)->f[H_STATE]) != HALT_HALTED) {
        vat_error(v, "this is not a turn that is halted");
        return NULL;
    }
    return OBJ(x);
}

/*
 * `aHaltedTurn _HaltInfo: #what`:
 *
 *   message, trace, summary   the error, as an error object gives it
 *   context     the context the error happened in, or nil once it has gone
 *   stack       that context and its senders, the newest first
 *   state       #halted, #resumed (it went on) or #ended
 *   reason      #error, #halt (it was sent halt), #pause or #step
 *   canRetry    whether what failed can be run again
 *   canProceed  whether it can go on with a value in place of what failed
 */
int halt_info_prim(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_HALT))
        return fail(v, "not a halted turn");
    if (!is_type(P_ARG(0), T_SYMBOL))
        return fail(v, "a halted turn is asked about itself with a symbol");
    Obj *h = OBJ(P_RECV);
    int live = INT_VAL(h->f[H_STATE]) == HALT_HALTED;
    const char *what = bytes_ptr(OBJ(P_ARG(0)));
    size_t len = bytes_len(OBJ(P_ARG(0)));
#define IS(s) (len == sizeof(s) - 1 && memcmp(what, s, len) == 0)
    if (IS("message")) {
        *res = h->f[H_MESSAGE];
    } else if (IS("trace")) {
        *res = h->f[H_TRACE];
    } else if (IS("summary")) {
        *res = h->f[H_SUMMARY];
    } else if (IS("kind")) {
        *res = h->f[H_KIND];
    } else if (IS("context")) {
        *res = h->f[H_CONTEXT];
    } else if (IS("stack")) {
        size_t n = 0;
        for (Value c = h->f[H_CONTEXT]; c != V_NIL; c = OBJ(c)->f[C_SENDER])
            n++;
        Obj *all = vat_alloc_values(v, T_ARRAY, n);
        Value c = OBJ(P_RECV)->f[H_CONTEXT];
        for (size_t i = 0; i < n; i++, c = OBJ(c)->f[C_SENDER])
            all->f[i] = c;
        *res = VAL(all);
    } else if (IS("state")) {
        int64_t state = INT_VAL(h->f[H_STATE]);
        *res = intern(v, state == HALT_HALTED    ? "halted"
                         : state == HALT_RESUMED ? "resumed"
                                                 : "ended");
    } else if (IS("reason")) {
        int64_t reason = INT_VAL(h->f[H_REASON]);
        *res = intern(v, reason == HALT_BY_STEP   ? "step"
                         : reason == HALT_BY_PAUSE ? "pause"
                         : reason == HALT_BY_HALT ? "halt"
                                                  : "error");
    } else if (IS("canRetry")) {
        *res = live && INT_VAL(h->f[H_RETRY_PC]) >= 0 ? V_TRUE : V_FALSE;
    } else if (IS("canProceed")) {
        *res = live && INT_VAL(h->f[H_BASE]) >= 0 ? V_TRUE : V_FALSE;
    } else {
        vat_error(v, "a halted turn cannot be asked for '%.60s'", what);
        return PRIM_FAIL;
    }
#undef IS
    return PRIM_OK;
}

/* `anything _Halt`: stop the turn here, as an error would, except that no
 * handler takes it. In a vat that does not halt it is an error. */
int halt_request_prim(Vat *v, Value *res)
{
    (void)res;
    v->halt_request = 1;
    vat_error(v, "halt");
    return PRIM_FAIL;
}

/* `aVat _Pause`: keep this turn as a halted one and tell nobody, so that
 * a later turn can go on with it (_HaltProceed:): it waits for something.
 * A vat need not halt on errors for that. */
int pause_prim(Vat *v, Value *res)
{
    (void)res;
    if (!v->turn_queued) {
        vat_error(v, "only a turn that a message began can pause");
        return PRIM_FAIL;
    }
    if (v->halted != V_NIL && obj_size(OBJ(v->halted)) >= MAX_HALTED) {
        vat_error(v, "this vat keeps as many turns as it can (%d)",
                  MAX_HALTED);
        return PRIM_FAIL;
    }
    v->halt_request = 2;
    vat_error(v, "pause");
    return PRIM_FAIL;
}

static void finish(Value from, Value upto)
{
    for (Value c = from; c != V_NIL;) {
        Obj *o = OBJ(c);
        Value next = o->f[C_SENDER];
        o->f[C_PC] = MK_INT(-1);
        o->f[C_SENDER] = V_NIL;
        if (c == upto)
            break;
        c = next;
    }
}

/*
 * The halted turn on ST(0) is about to go on in place of the running turn.
 * It leaves the vat's list. The running turn now owes its outcome to
 * everyone the halted turn owed, and its own contexts are finished, as a
 * return would leave them, so that a block made in one of them cannot
 * return into it. Everything that can go wrong must have been checked
 * before this is called.
 */
static void take_up(Vat *v)
{
    Value rest = array_without(v, v->halted, ST(0));
    v->halted = rest;

    size_t a = v->turn_extra == V_NIL ? 0 : obj_size(OBJ(v->turn_extra));
    Value owed = OBJ(ST(0))->f[H_OWED];
    size_t b = owed == V_NIL ? 0 : obj_size(OBJ(owed));
    Obj *all = vat_alloc_values(v, T_ARRAY, a + b);
    owed = OBJ(ST(0))->f[H_OWED];
    for (size_t i = 0; i < a; i++)
        all->f[i] = OBJ(v->turn_extra)->f[i];
    for (size_t i = 0; i < b; i++)
        all->f[a + i] = OBJ(owed)->f[i];
    v->turn_extra = VAL(all);

    Obj *h = OBJ(ST(0));
    h->f[H_OWED] = V_NIL;
    h->f[H_STATE] = MK_INT(HALT_RESUMED);
    finish(v->ctx, V_NIL);
    if (v->turn_limit > 0 && !v->step_armed) {
        /* A turn taken up again has a fresh allowance of fuel. The
         * scheduler gives it: leave the interpreter, as for a step. */
        v->step_enter = 1;
        v->waiting = 1;
    }
    if (v->step_armed) {
        /* It was asked to stop again: see step_run in environment.c. The
         * interpreter is running with fuel to spare, so it is made to
         * leave, the way a vat that has to wait leaves, and the scheduler
         * takes the turn from there a step at a time. */
        v->stepping = 1;
        v->step_armed = 0;
        v->step_enter = 1;
        v->waiting = 1;
    }
}

/*
 * `aHaltedTurn _HaltArm: depth`: when it next goes on, by whichever of the
 * four ways, it is to stop again at the first send or turn of a loop where
 * the running context is no deeper than `depth`; nil for any depth. What
 * depth to ask for is the debugger's business (into, over, out), and that
 * is written in Skep.
 */
int halt_arm_prim(Vat *v, Value *res)
{
    if (!halted(v, P_RECV))
        return PRIM_FAIL;
    if (P_ARG(0) != V_NIL && !IS_INT(P_ARG(0)))
        return fail(v, "a turn is stepped within a depth, or nil for any");
    v->step_depth = P_ARG(0) == V_NIL ? INT64_MAX / 4 : INT_VAL(P_ARG(0));
    v->step_armed = 1;
    *res = P_RECV;
    return PRIM_OK;
}

/* `aHaltedTurn _HaltRetry`: run the instruction that failed again. */
int halt_retry_prim(Vat *v, Value *res)
{
    (void)res;
    Obj *h = halted(v, P_RECV);
    if (!h)
        return PRIM_FAIL;
    if (INT_VAL(h->f[H_RETRY_PC]) < 0)
        return fail(v, "what failed in this turn cannot be run again; use "
                       "proceed:, restart: or return:from:");
    PUSH(P_RECV);
    take_up(v);
    h = OBJ(ST(0));
    Obj *top = OBJ(h->f[H_CONTEXT]);
    top->f[C_PC] = h->f[H_RETRY_PC];
    top->f[C_SP] = h->f[H_RETRY_SP];
    v->ctx = h->f[H_CONTEXT];
    h->f[H_CONTEXT] = V_NIL;
    POPN(1);
    return PRIM_ACTIVATED;
}

/* `aHaltedTurn _HaltProceed: value`: go on as if the expression that
 * failed had answered `value`. */
int halt_proceed_prim(Vat *v, Value *res)
{
    (void)res;
    Obj *h = halted(v, P_RECV);
    if (!h)
        return PRIM_FAIL;
    int64_t base = INT_VAL(h->f[H_BASE]);
    if (base < 0 || (size_t)base >= obj_size(OBJ(h->f[H_CONTEXT])))
        return fail(v, "this turn cannot go on from where it stopped; use "
                       "restart: or return:from:");
    PUSH(P_ARG(0));
    PUSH(P_RECV);
    take_up(v);
    h = OBJ(ST(0));
    Obj *top = OBJ(h->f[H_CONTEXT]);
    top->f[base] = ST(1);
    top->f[C_SP] = MK_INT(base + 1);
    top->f[C_PC] = h->f[H_NEXT];
    v->ctx = h->f[H_CONTEXT];
    h->f[H_CONTEXT] = V_NIL;
    POPN(2);
    return PRIM_ACTIVATED;
}

/*
 * The halted turn goes on from a new context put in the place of `ctx`,
 * which with everything it called is given up. With `answer` the new
 * context only answers `value`, so the turn goes on as if `ctx` had
 * returned it. Without, it runs the method `ctx` was running from the
 * start, with the same receiver and arguments: for a method that is the
 * one its selector finds now, so that a method written or corrected since
 * the turn halted is the one that runs.
 */
static int go_on_from(Vat *v, Value halt, Value ctx, int answer, Value value)
{
    Obj *h = halted(v, halt);
    if (!h)
        return PRIM_FAIL;
    Value c = h->f[H_CONTEXT];
    while (c != V_NIL && c != ctx)
        c = OBJ(c)->f[C_SENDER];
    if (!is_type(ctx, T_CONTEXT) || c == V_NIL)
        return fail(v, "that context is not part of this halted turn");

    Obj *co = OBJ(ctx);
    Value method = co->f[C_METHOD];
    Obj *m = OBJ(method);
    int block = (INT_VAL(m->f[M_FLAGS]) & METHOD_BLOCK) != 0;
    if (answer) {
        method = v->wk[WK_ANSWER];
        block = 0;
    } else if (!block) {
        Lookup lk;
        if (vat_lookup(v, co->f[C_SELF], m->f[M_NAME], &lk) &&
            lk.kind == LK_READ && is_type(lk.value, T_METHOD)) {
            Obj *found = OBJ(lk.value);
            if (INT_VAL(found->f[M_NARGS]) == INT_VAL(m->f[M_NARGS]) &&
                !(INT_VAL(found->f[M_FLAGS]) &
                  (METHOD_UNWRITTEN | METHOD_BLOCK)))
                method = lk.value;
        }
    }

    /* vat_new_context makes a context whose sender is the running one, so
     * for a moment the sender of `ctx` stands in as that. */
    PUSH(halt);
    PUSH(ctx);
    PUSH(value);
    PUSH(method);
    PUSH(v->ctx); /* ST(0) running, ST(1) method, ST(2) value, ST(3) ctx */
    v->ctx = OBJ(ST(3))->f[C_SENDER];
    PUSH(answer ? V_NIL : OBJ(ST(3))->f[C_SELF]);
    PUSH(ST(2));
    Obj *n = vat_new_context(v);
    POPN(2);
    v->ctx = ST(0);
    POPN(1); /* ST(0) method, ST(1) value, ST(2) ctx, ST(3) the halted turn */
    if (!n) {
        POPN(4);
        return PRIM_FAIL;
    }
    co = OBJ(ST(2));
    if (answer) {
        n->f[C_FIXED] = ST(1);
    } else {
        int64_t nargs = INT_VAL(OBJ(ST(0))->f[M_NARGS]);
        for (int64_t i = 0; i < nargs; i++)
            n->f[C_FIXED + i] = co->f[C_FIXED + i];
        if (block) {
            n->f[C_OUTER] = co->f[C_OUTER];
            n->f[C_HOME] = co->f[C_HOME];
        }
    }
    ST(0) = VAL(n); /* the method is in the context now */

    PUSH(ST(3));
    take_up(v);
    POPN(1);
    h = OBJ(ST(3));
    finish(h->f[H_CONTEXT], ST(2));
    h->f[H_CONTEXT] = V_NIL;
    v->ctx = ST(0);
    POPN(4);
    return PRIM_ACTIVATED;
}

/* `aHaltedTurn _HaltRestart: aContext` */
int halt_restart_prim(Vat *v, Value *res)
{
    (void)res;
    return go_on_from(v, P_RECV, P_ARG(0), 0, V_NIL);
}

/* `aHaltedTurn _HaltReturn: value From: aContext` */
int halt_return_prim(Vat *v, Value *res)
{
    (void)res;
    return go_on_from(v, P_RECV, P_ARG(1), 1, P_ARG(0));
}

/*
 * environment.c - many vats in one environment: mailboxes, promises and the
 * scheduler.
 *
 * An environment owns a set of vats. A vat runs one turn at a time, to the
 * end: a turn is one message being answered, or one block reacting to a
 * promise. What a vat has still to do is a queue in its own heap. What other
 * vats have sent it waits in its mailbox as bytes (wire.c) until the vat is
 * between turns, and is then read into the queue. So a vat never sees
 * another vat's memory, and never sees its own state change in mid-turn.
 *
 * The scheduler here uses one thread. It lets a turn finish before another
 * vat starts one, and takes the vats in order, so which turn runs next does
 * not depend on how the host slices the fuel or on when a collector runs:
 * the same program does the same things in the same order every time. The
 * mailbox is the only thing two vats both touch, which is what a scheduler
 * with several threads will need to lock.
 */
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define P_RECV (OBJ(v->ctx)->f[v->pbase])
#define P_ARG(i) (OBJ(v->ctx)->f[v->pbase + 1 + (i)])

#define SPAWN_HEAP (192u << 10)
#define VAT_ENDED "the vat that was asked has ended"

/* ------------------------------------------------------------- environment */

/* What was sealed has to be writable again before it is given back. */
static void template_unseal(SkepEnv *env)
{
    if (env->kernel && env->cfg.host.seal)
        env->cfg.host.seal(env->cfg.host.ud, env->kernel->bytes,
                           env->kernel->sealed, 0);
}

SkepEnv *skep_env_new(const SkepConfig *cfg, char *err, size_t errlen)
{
    Env *env = calloc(1, sizeof *env);
    if (!env)
        return NULL;
    if (cfg)
        env->cfg = *cfg;
    env->current = env->last = -1;
    if (!vat_create(env, NULL, env->cfg.heap_bytes, 1, err, errlen)) {
        template_unseal(env);
        template_free(env->kernel);
        free(env->vats);
        free(env);
        return NULL;
    }
    return env;
}

void skep_env_free(SkepEnv *env)
{
    if (!env)
        return;
    for (int i = 0; i < env->nvats; i++)
        vat_destroy(env->vats[i]);
    template_unseal(env);
    template_free(env->kernel);
    free(env->vats);
    free(env->ready[0].at);
    free(env->ready[1].at);
    free(env->order);
    free(env);
}

SkepVat *skep_env_main(SkepEnv *env) { return env->vats[0]; }

/* An ended vat keeps its record and gives back everything else. */
static Msg *msg_new(int kind, int from, int64_t target, int64_t reply,
                    const Wire *w);
static int post(Vat *by, int to, Msg *m);
static void hand_over(Vat *v, Msg *m);

/* With several threads this runs under the lock, in the thread that
 * holds `t`, and what it sends goes out with what `t` had still to send. */
static void ready_push(Env *env, Vat *t);

static void vat_finalize(Vat *t)
{
    /* What it held inside an attempt was never sent, and is not now. */
    attempt_forget(t);
    /* Whoever supervises it hears that it is gone. */
    if (t->sup_vat >= 0 && t->sup_vat != t->id &&
        !t->env->vats[t->sup_vat]->ended) {
        Wire w;
        memset(&w, 0, sizeof w);
        wire_int(&w, t->id);
        post(t, t->sup_vat, msg_new(MSG_ENDED, t->id, t->sup_id, -1, &w));
        wire_free(&w);
    }
    while (t->in_head) {
        Msg *m = t->in_head;
        t->in_head = m->next;
        free(m);
    }
    t->in_tail = NULL;
    fars_release(t);
    while (t->refs_head) {
        RefNote *n = t->refs_head;
        t->refs_head = n->next;
        free(n);
    }
    t->refs_tail = NULL;
    t->export_refs = t->method_caches = V_NIL;
    free(t->space);
    free(t->symtab);
    t->space = t->top = t->limit = NULL;
    t->space_size = t->live_after_gc = 0;
    t->symtab = NULL;
    t->symcap = t->symcount = 0;
    t->ctx = t->result = t->lobby = t->prim_method = V_NIL;
    t->wait_request = t->held = t->q_head = t->q_tail = V_NIL;
    t->exports = t->pending = t->turn_promise = V_NIL;
    t->turn_what = t->wait_name = V_NIL;
    t->halted = t->turn_extra = V_NIL; /* its kept turns are gone too */
    for (int i = 0; i < WK_COUNT; i++)
        t->wk[i] = V_NIL;
    t->nstack = 0;
    t->nexports = 0;
    t->waiting = t->pending_error = t->ending = t->stopped = 0;
    t->turn_queued = 0;
    t->end_asked = t->collect_asked = 0;
    t->ended = 1;
    /* Promises in other vats that were waiting on this one will never be
     * answered. Each vat finds its own (break_orphans), so on several
     * threads each is to be taken up. */
    t->ended_at = ++t->env->ends;
    if (t->env->threaded)
        for (int i = 0; i < t->env->nvats; i++)
            ready_push(t->env, t->env->vats[i]);
}

/* The vats the host is to answer are those it has been told of: see
 * env_run for when that is. */
SkepVat *skep_env_waiting(SkepEnv *env)
{
    for (int i = 0; i < env->nvats; i++)
        if (env->vats[i]->waiting && env->vats[i]->shown)
            return env->vats[i];
    return NULL;
}

static int runnable(const Vat *v);

int skep_env_idle(SkepEnv *env)
{
    /* A vat the host has not been told of yet is something still to
     * come: the next call tells it. */
    for (int i = 0; i < env->nvats; i++)
        if (runnable(env->vats[i]) ||
            (env->vats[i]->waiting && !env->vats[i]->shown))
            return 0;
    return 1;
}

SkepVat *skep_env_waiting_after(SkepEnv *env, SkepVat *after)
{
    for (int i = after ? after->id + 1 : 0; i < env->nvats; i++)
        if (env->vats[i]->waiting && env->vats[i]->shown)
            return env->vats[i];
    return NULL;
}

void skep_env_stats(SkepEnv *env, SkepStats *out)
{
    memset(out, 0, sizeof *out);
    for (int i = 0; i < env->nvats; i++) {
        Vat *v = env->vats[i];
        out->gc_count += v->gc_count;
        out->sends += v->send_count;
        out->cache_hits += v->ic_hits;
        out->instructions += v->instr_count;
        out->turns += v->turn_count;
        out->yields += v->yield_count;
        out->allocated_bytes += v->alloc_bytes;
        if (v->ended)
            continue;
        out->heap_used += (size_t)(v->top - v->space);
        out->heap_size += v->space_size;
    }
    out->vats = (uint64_t)env->nvats;
    out->messages = env->messages;
}

/* --------------------------------------------------------------- mailboxes */

static Msg *msg_new(int kind, int from, int64_t target, int64_t reply,
                    const Wire *w)
{
    Msg *m = malloc(sizeof *m + w->n);
    if (!m)
        vat_fatal("out of memory");
    m->next = NULL;
    m->kind = kind;
    m->from = from;
    m->target = target;
    m->reply = reply;
    m->memo = w->memo;
    m->len = w->n;
    memcpy(m->data, w->p, w->n);
    return m;
}

/*
 * The environment's lock, when the environment is run on several threads: for
 * what belongs to the environment and not to one vat. A thread takes it
 * through the vat it is running, which counts, so that a primitive that has it
 * already (vat_of) can call what takes it again.
 */
void vat_lock(Vat *v)
{
    Env *env = v->env;
    if (env->threaded && v->locked++ == 0)
        env->cfg.host.lock(env->cfg.host.ud);
}

void vat_unlock(Vat *v)
{
    Env *env = v->env;
    if (env->threaded && --v->locked == 0)
        env->cfg.host.unlock(env->cfg.host.ud);
}

/* A primitive that looked at another vat is over. It may have given
 * that vat something to do: resumed it, or asked for it to be ended. */
void vat_looked(Vat *v)
{
    if (v->looked) {
        ready_push(v->env, v->looked);
        v->looked = NULL;
    }
    v->locked = 1;
    vat_unlock(v);
}

/* Whether vat `id` is no longer there, asked by a thread running `v`. On
 * several threads: whether it was so when this slice began, which is what
 * else the vat goes by (inbox_open). */
static int vat_gone(Vat *v, int id)
{
    Env *env = v->env;
    vat_lock(v);
    int gone = id < 0 || id >= env->nvats ||
               (env->vats[id]->ended &&
                (!env->threaded || env->vats[id]->ended_at <= v->ends_got));
    vat_unlock(v);
    return gone;
}

/* A vat may have something to do: a thread will come for it. The lock
 * is held. */
static void ready_push(Env *env, Vat *t)
{
    if (!env->threaded || t->queued || t->ended)
        return;
    int which = t->spent != 0;
    if (env->ready[which].count == env->ready[which].cap) {
        int old = env->ready[which].cap;
        int cap = old ? old * 2 : 16;
        int *ring = malloc((size_t)cap * sizeof *ring);
        if (!ring)
            vat_fatal("out of memory");
        for (int i = 0; i < env->ready[which].count; i++)
            ring[i] = env->ready[which].at[(env->ready[which].head + i) &
                                           (old - 1)];
        free(env->ready[which].at);
        env->ready[which].at = ring;
        env->ready[which].head = 0;
        env->ready[which].cap = cap;
    }
    /* The size is a power of two. */
    env->ready[which].at[(env->ready[which].head + env->ready[which].count++) &
                         (env->ready[which].cap - 1)] = t->id;
    t->queued = 1;
}

/* Into the mailbox. Returns 0, having dropped the message, if the vat is
 * not there. With several threads the caller has the lock. */
static int post_now(Env *env, int to, Msg *m)
{
    if (to < 0 || to >= env->nvats || env->vats[to]->ended) {
        free(m);
        return 0;
    }
    Vat *t = env->vats[to];
    m->next = NULL;
    if (t->in_tail)
        t->in_tail->next = m;
    else
        t->in_head = m;
    t->in_tail = m;
    ready_push(env, t);
    return 1;
}

/*
 * Vat `by` sends a message. On one thread it is in the other vat's
 * mailbox at once, and 0 says that vat is not there. On several it is
 * kept until the slice `by` is running ends (flush), so that all a slice
 * gives to the others it gives at one moment; if the other vat turns out
 * not to be there, that is dealt with then.
 */
static int post(Vat *by, int to, Msg *m)
{
    if (by->attempt != V_NIL) {
        /* Inside an attempt nothing goes out: it is kept, and sent when
         * the attempt is, or dropped with it (attempt_keep_prim). */
        m->to = to;
        m->next = NULL;
        if (by->held_tail)
            by->held_tail->next = m;
        else
            by->held_head = m;
        by->held_tail = m;
        by->held_count++;
        return 1;
    }
    if (!by->env->threaded)
        return post_now(by->env, to, m);
    m->to = to;
    m->next = NULL;
    if (by->out_tail)
        by->out_tail->next = m;
    else
        by->out_head = m;
    by->out_tail = m;
    return 1;
}

/* The next message in the vat's mailbox, or NULL. On several threads: of
 * what was in it when this slice began. */
static Msg *inbox_take(Vat *v)
{
    int threaded = v->env->threaded;
    Msg **head = threaded ? &v->got_head : &v->in_head;
    Msg **tail = threaded ? &v->got_tail : &v->in_tail;
    Msg *m = *head;
    if (m) {
        *head = m->next;
        if (!*head)
            *tail = NULL;
    }
    return m;
}

/* A slice begins: what is in the vat's mailbox is what it will be given.
 * The lock is held, and so is the vat. */
static void inbox_open(Vat *v)
{
    v->slice_read = 0;
    v->got_head = v->in_head;
    v->got_tail = v->in_tail;
    v->in_head = v->in_tail = NULL;
    v->gotref_head = v->refs_head;
    v->gotref_tail = v->refs_tail;
    v->refs_head = v->refs_tail = NULL;
    v->ends_got = v->env->ends;
}

/* It is over: what the vat did not come to read goes back, before what
 * has come in since. */
static void inbox_close(Vat *v)
{
    if (v->got_head) {
        v->got_tail->next = v->in_head;
        if (!v->in_head)
            v->in_tail = v->got_tail;
        v->in_head = v->got_head;
        v->got_head = v->got_tail = NULL;
    }
    if (v->gotref_head) {
        v->gotref_tail->next = v->refs_head;
        if (!v->refs_head)
            v->refs_tail = v->gotref_tail;
        v->refs_head = v->gotref_head;
        v->gotref_head = v->gotref_tail = NULL;
    }
}

/* ----------------------------------------------------- queues and promises */

/*
 * The helpers below take their operands from the root stack and pop them,
 * because every one of them allocates.
 */

static Value promise_new(Vat *v)
{
    Obj *p = vat_alloc_values(v, T_PROMISE, PR_SIZE);
    p->f[PR_STATE] = MK_INT(PROMISE_PENDING);
    return VAL(p);
}

/* Add an entry to the end of the vat's queue.
 * ST(3) a, ST(2) b, ST(1) c, ST(0) promise. */
static void queue_push(Vat *v, int kind, int reply_vat, int64_t reply_id)
{
    Obj *n = vat_alloc_values(v, T_ARRAY, Q_SIZE);
    n->f[Q_KIND] = MK_INT(kind);
    n->f[Q_A] = ST(3);
    n->f[Q_B] = ST(2);
    n->f[Q_C] = ST(1);
    n->f[Q_PROMISE] = ST(0);
    n->f[Q_REPLY_VAT] = MK_INT(reply_vat);
    n->f[Q_REPLY_ID] = MK_INT(reply_id);
    if (v->q_tail == V_NIL)
        v->q_head = VAL(n);
    else
        OBJ(v->q_tail)->f[Q_NEXT] = VAL(n);
    v->q_tail = VAL(n);
    POPN(4);
}

/* Add a waiter to a pending promise.
 * ST(3) the promise, ST(2) a, ST(1) b, ST(0) c. */
static void waiter_add(Vat *v, int kind)
{
    Obj *w = vat_alloc_values(v, T_ARRAY, W_SIZE);
    w->f[W_KIND] = MK_INT(kind);
    w->f[W_A] = ST(2);
    w->f[W_B] = ST(1);
    w->f[W_C] = ST(0);
    Obj *p = OBJ(ST(3));
    if (p->f[PR_LAST] == V_NIL)
        p->f[PR_FIRST] = VAL(w);
    else
        OBJ(p->f[PR_LAST])->f[W_NEXT] = VAL(w);
    p->f[PR_LAST] = VAL(w);
    POPN(4);
}

/*
 * Promises waiting for an answer from another vat are kept in a table, and
 * the other vat is given the index. An entry is two words: the promise, and
 * the vat it is waiting on, so that the promise can be broken if that vat
 * ends. A free entry holds the index of the next free one. ST(0) is the
 * promise and stays.
 */
static int64_t pending_add(Vat *v, int waiting_on)
{
    if (v->pending_free < 0) {
        size_t old = v->pending == V_NIL ? 0 : obj_size(OBJ(v->pending)) / 2;
        size_t cap = old ? old * 2 : 8;
        Obj *a = vat_alloc_values(v, T_ARRAY, cap * 2);
        if (old)
            memcpy(a->f, OBJ(v->pending)->f, old * 2 * sizeof(Value));
        for (size_t i = old; i < cap; i++)
            a->f[2 * i] = MK_INT(i + 1 < cap ? (int64_t)(i + 1) : -1);
        v->pending = VAL(a);
        v->pending_free = (int64_t)old;
    }
    int64_t id = v->pending_free;
    Obj *a = OBJ(v->pending);
    v->pending_free = INT_VAL(a->f[2 * id]);
    a->f[2 * id] = ST(0);
    a->f[2 * id + 1] = MK_INT(waiting_on);
    return id;
}

static Value pending_take(Vat *v, int64_t id)
{
    if (v->pending == V_NIL || id < 0 ||
        (size_t)id >= obj_size(OBJ(v->pending)) / 2)
        return V_NIL;
    Obj *a = OBJ(v->pending);
    Value p = a->f[2 * id];
    if (!is_type(p, T_PROMISE))
        return V_NIL;
    a->f[2 * id] = MK_INT(v->pending_free);
    a->f[2 * id + 1] = V_NIL;
    v->pending_free = id;
    return p;
}

/* An error as Skep code sees it. ST(3) message, ST(2) trace, ST(1) summary,
 * all strings, ST(0) the kind, a symbol; they are popped. */
static Value error_from_parts(Vat *v)
{
    size_t n = obj_size(OBJ(v->wk[WK_ERROR_PROTO]));
    Obj *e = vat_alloc_values(v, T_SLOTS, n);
    memcpy(e->f, OBJ(v->wk[WK_ERROR_PROTO])->f, n * sizeof(Value));
    e->f[2] = ST(3);
    e->f[3] = ST(2);
    e->f[4] = ST(1);
    e->f[5] = ST(0);
    POPN(4);
    return VAL(e);
}

/* The text must not be in the heap. */
static Value error_object(Vat *v, const char *message, const char *trace,
                          const char *summary, const char *kind)
{
    PUSH(str_new(v, message, strlen(message)));
    PUSH(str_new(v, trace, strlen(trace)));
    PUSH(str_new(v, summary, strlen(summary)));
    PUSH(sym_intern(v, kind, strlen(kind)));
    return error_from_parts(v);
}

/*
 * An error with nowhere left to go in a vat: it ended a turn nobody was
 * waiting on, or broke a promise nobody had asked to hear about. The vat's
 * supervisor is sent `failed: anError in: aVat`. With no supervisor, or when
 * the error came from a supervisor's own handling of one (`to_host`), it
 * goes to the host. Nothing here allocates.
 */
typedef struct ErrText {
    char message[512], trace[2048], summary[512], kind[32];
} ErrText;

static void copy_text(char *dst, size_t cap, Value s, const char *otherwise)
{
    const char *p = otherwise;
    size_t n = strlen(otherwise);
    if (is_str(s) || is_type(s, T_SYMBOL)) {
        p = bytes_ptr(OBJ(s));
        n = bytes_len(OBJ(s));
    }
    if (n >= cap)
        n = cap - 1;
    memcpy(dst, p, n);
    dst[n] = 0;
}

/* Whether a value is an error object as the VM makes them. */
static int is_error(const Vat *v, Value x)
{
    return is_type(x, T_SLOTS) && obj_size(OBJ(x)) >= 6 &&
           OBJ(x)->f[1] == v->wk[WK_ERROR];
}

static void err_text_of(const Vat *v, Value error, ErrText *t)
{
    int shaped = is_error(v, error);
    copy_text(t->message, sizeof t->message,
              shaped ? OBJ(error)->f[2] : V_NIL, "an error");
    copy_text(t->trace, sizeof t->trace, shaped ? OBJ(error)->f[3] : V_NIL, "");
    copy_text(t->summary, sizeof t->summary,
              shaped ? OBJ(error)->f[4] : V_NIL, "an error");
    copy_text(t->kind, sizeof t->kind,
              shaped ? OBJ(error)->f[5] : V_NIL, "error");
}

static void unhandled(Vat *v, const ErrText *t, int is_result, int to_host)
{
    Env *env = v->env;
    if (!to_host && v->sup_vat >= 0 && !vat_gone(v, v->sup_vat)) {
        Wire w;
        memset(&w, 0, sizeof w);
        wire_array(&w, 5);
        wire_text(&w, 's', t->message, strlen(t->message));
        wire_text(&w, 's', t->trace, strlen(t->trace));
        wire_text(&w, 's', t->summary, strlen(t->summary));
        wire_text(&w, 'y', t->kind, strlen(t->kind));
        wire_int(&w, v->id);
        post(v, v->sup_vat, msg_new(MSG_FAILED, v->id, v->sup_id, -1, &w));
        wire_free(&w);
        return;
    }
    if (env->cfg.host.unhandled) {
        vat_says(v);
        env->cfg.host.unhandled(env->cfg.host.ud, v->id, t->message, t->trace,
                                is_result);
        vat_said(v);
    }
}

/* Put "settle this promise" on the queue. Nothing here is rooted by the
 * caller, and nothing needs to be: no allocation happens before the push. */
static void queue_settle(Vat *v, Value promise, int state, Value value)
{
    PUSH(promise);
    PUSH(MK_INT(state));
    PUSH(value);
    PUSH(V_NIL);
    queue_push(v, Q_SETTLE, -1, -1);
}

/*
 * Tell another vat how the promise it holds came out. ST(0) is the value,
 * or the error if the promise is broken; it is popped. An error travels as
 * its three strings and its kind, and is an error object again on the other side.
 */
static void post_outcome(Vat *v, int state, int to, int64_t id)
{
    Wire w;
    memset(&w, 0, sizeof w);
    if (state == PROMISE_RESOLVED && wire_encode(v, &w, WIRE_MESSAGE) < 0) {
        /* The answer cannot travel. Say that instead. */
        wire_free(&w);
        ST(0) = error_object(v, v->err, "", v->err_plain, v->err_kind);
        state = PROMISE_BROKEN;
    }
    if (state == PROMISE_BROKEN) {
        ErrText t;
        err_text_of(v, ST(0), &t);
        wire_array(&w, 4);
        wire_text(&w, 's', t.message, strlen(t.message));
        wire_text(&w, 's', t.trace, strlen(t.trace));
        wire_text(&w, 's', t.summary, strlen(t.summary));
        wire_text(&w, 'y', t.kind, strlen(t.kind));
    }
    post(v, to,
         msg_new(state == PROMISE_RESOLVED ? MSG_RESOLVE : MSG_BREAK, v->id,
                 id, -1, &w));
    wire_free(&w);
    POPN(1);
}

/*
 * Send a message, eventually. ST(3) is the receiver, ST(2) the selector,
 * ST(1) the arguments and ST(0) a promise for the answer, or nil if no one
 * wants it. All four are popped. `arrived` says that it is not this vat's
 * own: another vat sent it to a promise here.
 *
 *   an object of this vat     the message joins this vat's queue
 *   a far reference           it is written out and put in the other vat's
 *                             mailbox; the promise waits in the pending table
 *   a pending promise         it waits there, and is sent to whatever the
 *                             promise is resolved with
 *   a broken promise          the answer is broken in the same way
 *
 * If the message cannot be written out, the error is raised here when
 * `raise` is set (returning -1), and breaks the answer otherwise. A message
 * for a vat that has ended is not an error in the sender: it is dropped and
 * its answer is broken.
 */
static int dispatch(Vat *v, int raise, int arrived)
{
    for (;;) {
        Value target = ST(3);
        if (is_type(target, T_PROMISE)) {
            Obj *p = OBJ(target);
            int state = (int)INT_VAL(p->f[PR_STATE]);
            if (state == PROMISE_PENDING) {
                waiter_add(v, arrived ? W_ARRIVED : W_MESSAGE);
                return 0;
            }
            if (state == PROMISE_RESOLVED) {
                ST(3) = p->f[PR_VALUE];
                continue;
            }
            Value answer = ST(0), error = p->f[PR_VALUE];
            POPN(4);
            if (answer != V_NIL)
                queue_settle(v, answer, PROMISE_BROKEN, error);
            return 0;
        }
        if (!is_type(target, T_FAR)) {
            queue_push(v, arrived ? Q_ARRIVED : Q_SEND, -1, -1);
            return 0;
        }

        Wire w;
        memset(&w, 0, sizeof w);
        wire_array(&w, 2);
        wire_text(&w, 'y', bytes_ptr(OBJ(ST(2))), bytes_len(OBJ(ST(2))));
        PUSH(ST(1));
        int r = wire_encode(v, &w, WIRE_MESSAGE);
        POPN(1);
        if (r < 0) {
            wire_free(&w);
            if (raise || ST(0) == V_NIL) {
                POPN(4);
                return -1;
            }
            Value error = error_object(v, v->err, "", v->err_plain, v->err_kind);
            Value answer = ST(0);
            POPN(4);
            queue_settle(v, answer, PROMISE_BROKEN, error);
            return -1;
        }
        Obj *far = OBJ(ST(3));
        int to = (int)INT_VAL(far->f[FAR_VAT]);
        int64_t there = INT_VAL(far->f[FAR_ID]);
        int64_t reply = ST(0) == V_NIL ? -1 : pending_add(v, to);
        int sent = post(v, to, msg_new(MSG_SEND, v->id, there, reply, &w));
        wire_free(&w);
        if (!sent && reply >= 0) {
            pending_take(v, reply);
            Value error = error_object(v, VAT_ENDED, "", VAT_ENDED, "ended");
            Value answer = ST(0);
            POPN(4);
            queue_settle(v, answer, PROMISE_BROKEN, error);
            return 0;
        }
        POPN(4);
        return 0;
    }
}

/*
 * Give a promise its outcome and deal with everyone waiting on it.
 * ST(1) is the promise and ST(0) the value, or the error; both are popped.
 * A promise resolved with another promise of this vat takes that one's
 * outcome, now if it has one and otherwise when it gets one.
 */
static void settle(Vat *v, int state)
{
    if (!is_type(ST(1), T_PROMISE) ||
        INT_VAL(OBJ(ST(1))->f[PR_STATE]) != PROMISE_PENDING) {
        POPN(2);
        return;
    }
    Obj *p = OBJ(ST(1));
    if (state == PROMISE_RESOLVED && is_type(ST(0), T_PROMISE)) {
        Obj *q = OBJ(ST(0));
        if (q == p) {
            ST(0) = error_object(v, "a promise was resolved with itself", "",
                                 "a promise was resolved with itself",
                                 "argument");
            state = PROMISE_BROKEN;
        } else if (INT_VAL(q->f[PR_STATE]) == PROMISE_PENDING) {
            Value follower = ST(1), leader = ST(0);
            POPN(2);
            PUSH(leader);
            PUSH(follower);
            PUSH(V_NIL);
            PUSH(V_NIL);
            waiter_add(v, W_FOLLOW);
            return;
        } else {
            state = (int)INT_VAL(q->f[PR_STATE]);
            ST(0) = q->f[PR_VALUE];
        }
    }
    p = OBJ(ST(1));
    p->f[PR_STATE] = MK_INT(state);
    p->f[PR_VALUE] = ST(0);
    if (state == PROMISE_BROKEN && p->f[PR_FIRST] == V_NIL) {
        /* Broken, and nobody has asked to hear about it. */
        ErrText text;
        err_text_of(v, ST(0), &text);
        unhandled(v, &text,
                  v->id == 0 && (ST(1) == v->result || ST(1) == v->held), 0);
    }
    PUSH(p->f[PR_FIRST]); /* ST(0) waiter, ST(1) value, ST(2) the promise */
    p->f[PR_FIRST] = p->f[PR_LAST] = V_NIL;

    while (ST(0) != V_NIL) {
        Obj *w = OBJ(ST(0));
        Value a = w->f[W_A], b = w->f[W_B], c = w->f[W_C], value = ST(1);
        int resolved = state == PROMISE_RESOLVED;
        switch ((int)INT_VAL(w->f[W_KIND])) {
        case W_REACT: {
            Value block = resolved ? a : b;
            if (block == V_NIL) {
                /* No one here handles this outcome: it passes through. */
                queue_settle(v, c, state, value);
            } else {
                PUSH(block);
                PUSH(value);
                PUSH(V_NIL);
                PUSH(c);
                queue_push(v, Q_REACT, -1, -1);
            }
            break;
        }
        case W_MESSAGE:
        case W_ARRIVED:
            if (resolved) {
                int arrived = w->f[W_KIND] == MK_INT(W_ARRIVED);
                PUSH(value);
                PUSH(a);
                PUSH(b);
                PUSH(c);
                dispatch(v, 0, arrived);
            } else if (c != V_NIL) {
                queue_settle(v, c, state, value);
            }
            break;
        case W_FORWARD:
            PUSH(value);
            post_outcome(v, state, (int)INT_VAL(a), INT_VAL(b));
            break;
        default: /* W_FOLLOW */
            queue_settle(v, a, state, value);
            break;
        }
        ST(0) = OBJ(ST(0))->f[W_NEXT];
    }
    POPN(3);
}

/* ------------------------------------------------------------------- turns */

/* Read the mailbox into the queue. */
static void drain(Vat *v)
{
    Msg *m;
    while ((m = inbox_take(v)) != NULL) {
        if (v->env->threaded)
            v->msgs_read++; /* added to the environment's count under the lock */
        else
            v->env->messages++;
        Value x = wire_decode(v, m->data, m->len, m->memo);

        if (m->kind == MSG_FAILED) {
            /* For a supervisor here: the error, and the vat it was in. */
            PUSH(x);
            Obj *parts = OBJ(ST(0));
            int64_t whose = INT_VAL(parts->f[4]);
            PUSH(parts->f[0]);
            PUSH(parts->f[1]);
            PUSH(parts->f[2]);
            PUSH(parts->f[3]);
            Value error = error_from_parts(v); /* pops the four */
            ST(0) = error;
            Obj *vat = vat_alloc_values(v, T_VAT, VAT_SIZE);
            vat->f[VAT_ID] = MK_INT(whose);
            PUSH(VAL(vat));
            Obj *args = vat_alloc_values(v, T_ARRAY, 2);
            args->f[0] = ST(1);
            args->f[1] = ST(0);
            POPN(2);
            PUSH(vat_exported(v, m->target));
            PUSH(v->wk[WK_SYM_FAILED]);
            PUSH(VAL(args));
            PUSH(V_NIL);
            queue_push(v, Q_SEND, SUPERVISING, -1);
        } else if (m->kind == MSG_ENDED) {
            /* For a supervisor here, if it has something to say about it:
             * one that does not answer ended: is not asked. */
            Value target = vat_exported(v, m->target);
            Lookup lk;
            if (vat_lookup(v, target, v->wk[WK_SYM_ENDED], &lk)) {
                PUSH(target);
                Obj *vat = vat_alloc_values(v, T_VAT, VAT_SIZE);
                vat->f[VAT_ID] = x; /* the vat's number, an integer */
                PUSH(VAL(vat));
                Obj *args = vat_alloc_values(v, T_ARRAY, 1);
                args->f[0] = ST(0);
                POPN(1);
                PUSH(v->wk[WK_SYM_ENDED]);
                PUSH(VAL(args));
                PUSH(V_NIL);
                queue_push(v, Q_SEND, SUPERVISING, -1);
            }
        } else if (m->kind == MSG_SEND) {
            Value target = vat_exported(v, m->target);
            Obj *pair = OBJ(x);
            PUSH(target);
            PUSH(pair->f[0]);
            PUSH(pair->f[1]);
            if (!is_type(target, T_PROMISE)) {
                PUSH(V_NIL);
                /* Who sends to number 0 has the vat itself, and with it all
                 * that is in it: `aVat traits`. */
                queue_push(v, m->target == 0 ? Q_SEND : Q_ARRIVED, m->from,
                           m->reply);
            } else {
                /* A message for whatever the promise comes to. Its answer
                 * returns to the sender through a promise of our own. */
                if (m->reply >= 0) {
                    PUSH(promise_new(v));
                    PUSH(ST(0));
                    PUSH(MK_INT(m->from));
                    PUSH(MK_INT(m->reply));
                    PUSH(V_NIL);
                    waiter_add(v, W_FORWARD);
                } else {
                    PUSH(V_NIL);
                }
                dispatch(v, 0, 1);
            }
        } else {
            PUSH(x);
            Value promise = pending_take(v, m->target);
            if (promise == V_NIL) {
                POPN(1);
            } else if (m->kind == MSG_RESOLVE) {
                Value value = ST(0);
                POPN(1);
                queue_settle(v, promise, PROMISE_RESOLVED, value);
            } else {
                /* The table no longer holds the promise; keep it rooted
                 * while the error object is made. */
                Obj *parts = OBJ(ST(0));
                Value a = parts->f[0], b = parts->f[1], c = parts->f[2];
                Value d = parts->f[3];
                ST(0) = promise;
                PUSH(a);
                PUSH(b);
                PUSH(c);
                PUSH(d);
                Value error = error_from_parts(v);
                promise = ST(0);
                POPN(1);
                queue_settle(v, promise, PROMISE_BROKEN, error);
            }
        }
        free(m);
    }
    /* Only now: a message that was sent to an export before its last
     * reference went has been read above, and holds the object itself. */
    refs_apply(v);
}

static void refs_now(Env *env, RefNote *n)
{
    if (n->vat < 0 || n->vat >= env->nvats || env->vats[n->vat]->ended) {
        free(n);
        return;
    }
    Vat *t = env->vats[n->vat];
    n->next = NULL;
    if (t->refs_tail)
        t->refs_tail->next = n;
    else
        t->refs_head = n;
    t->refs_tail = n;
}

/* Vat `by` changes how many references are out to an export of another
 * vat. Kept until the slice ends, like a message, on several threads. */
void refs_post(Vat *by, int vat, int64_t id, int64_t delta)
{
    Env *env = by->env;
    if (!env)
        return;
    RefNote *n = malloc(sizeof *n);
    if (!n)
        vat_fatal("out of memory");
    n->next = NULL;
    n->id = id;
    n->delta = delta;
    n->vat = vat;
    if (by->attempt != V_NIL) {
        /* A reference that went with a held message, or was dropped
         * inside an attempt: counted when the attempt is kept. Undone,
         * the vat has the references it had, and nothing was said. */
        if (by->heldref_tail)
            by->heldref_tail->next = n;
        else
            by->heldref_head = n;
        by->heldref_tail = n;
        by->heldref_count++;
        return;
    }
    if (!env->threaded) {
        refs_now(env, n);
        return;
    }
    if (by->outref_tail)
        by->outref_tail->next = n;
    else
        by->outref_head = n;
    by->outref_tail = n;
}

/*
 * Break the promises that are waiting on a vat that has ended. Done after
 * the mailbox is read, so an answer the vat sent before it ended still
 * counts.
 */
static void break_orphans(Vat *v)
{
    uint64_t ends = v->env->threaded ? v->ends_got : v->env->ends;
    if (v->ends_seen == ends)
        return;
    v->ends_seen = ends;
    size_t n = v->pending == V_NIL ? 0 : obj_size(OBJ(v->pending)) / 2;
    for (size_t i = 0; i < n; i++) {
        Obj *a = OBJ(v->pending);
        if (!is_type(a->f[2 * i], T_PROMISE) ||
            !vat_gone(v, (int)INT_VAL(a->f[2 * i + 1])))
            continue;
        PUSH(pending_take(v, (int64_t)i));
        Value error = error_object(v, VAT_ENDED, "", VAT_ENDED, "ended");
        Value promise = ST(0);
        POPN(1);
        queue_settle(v, promise, PROMISE_BROKEN, error);
    }
}

/*
 * Take the next thing off the vat's queue and set up a context for it.
 * Returns 0 if there was nothing that needs code to run.
 *
 * A message is delivered by `traits vat deliver:to:with:`, a kernel method
 * that performs it, so a delivered message goes through exactly the lookup
 * and the hooks an ordinary send does. One from another vat that its
 * receiver is not open to starts in `arrived:to:with:`, which refuses it.
 */
static int start_turn(Vat *v)
{
    /* On several threads a vat is given its mailbox once in a slice, as
     * the slice begins (inbox_open), as what it gives the others is given
     * when it ends; it reads it when it first starts a turn. */
    if (!v->env->threaded || !v->slice_read) {
        v->slice_read = 1;
        drain(v);
        break_orphans(v);
    }
    for (;;) {
        Value node = v->q_head;
        if (node == V_NIL)
            return 0;
        Obj *n = OBJ(node);
        v->q_head = n->f[Q_NEXT];
        if (v->q_head == V_NIL)
            v->q_tail = V_NIL;
        int kind = (int)INT_VAL(n->f[Q_KIND]);
        if (kind == Q_SETTLE) {
            int state = (int)INT_VAL(n->f[Q_B]);
            PUSH(n->f[Q_A]);
            PUSH(n->f[Q_C]);
            settle(v, state);
            continue;
        }

        v->held = v->result;
        v->turn_used = 0;
        v->turn_queued = 1;
        v->turn_promise = n->f[Q_PROMISE];
        v->turn_reply_vat = (int)INT_VAL(n->f[Q_REPLY_VAT]);
        v->turn_reply_id = INT_VAL(n->f[Q_REPLY_ID]);
        v->turn_what = kind == Q_REACT ? V_TRUE : n->f[Q_B];
        v->turn_count++;
        v->err[0] = 0;
        v->trace[0] = 0;
        v->ctx = V_NIL;
        PUSH(node);
        Obj *c;
        if (kind != Q_REACT) {
            int refused = 0;
            if (kind == Q_ARRIVED && v->wk[WK_ARRIVED] != V_NIL) {
                int reach = outside_reach(v, n->f[Q_A], n->f[Q_B]);
                refused = reach != REACH_OPEN && reach != REACH_NONE;
            }
            PUSH(v->wk[WK_VAT]);
            PUSH(v->wk[refused ? WK_ARRIVED : WK_TURN]);
            c = vat_new_context(v);
            POPN(2);
            n = OBJ(ST(0));
            c->f[C_FIXED] = n->f[Q_B];
            c->f[C_FIXED + 1] = n->f[Q_A];
            c->f[C_FIXED + 2] = n->f[Q_C];
        } else {
            Obj *b = OBJ(n->f[Q_A]);
            PUSH(b->f[B_SELF]);
            PUSH(b->f[B_METHOD]);
            c = vat_new_context(v);
            POPN(2);
            n = OBJ(ST(0));
            b = OBJ(n->f[Q_A]);
            c->f[C_OUTER] = b->f[B_OUTER];
            c->f[C_HOME] = b->f[B_HOME];
            if (INT_VAL(OBJ(b->f[B_METHOD])->f[M_NARGS]) == 1)
                c->f[C_FIXED] = n->f[Q_B];
        }
        POPN(1);
        v->ctx = VAL(c);
        return 1;
    }
}

/*
 * Hand a turn's outcome to one of those it is owed to: a promise of this
 * vat, a vat that waits for a reply under `id`, or nobody. ST(0) is the
 * value, or the error if `state` is PROMISE_BROKEN; it is popped.
 */
static void deliver(Vat *v, int state, Value promise, int to, int64_t id)
{
    if (promise != V_NIL) {
        Value value = ST(0);
        POPN(1);
        PUSH(promise);
        PUSH(value);
        settle(v, state);
    } else if (id < 0) {
        if (state == PROMISE_BROKEN && to != OWED_HOST) {
            /* Nobody was waiting for this turn's answer. An error in a
             * supervisor's handler goes to the host, so that two vats
             * supervising each other cannot pass one back and forth. */
            ErrText text;
            err_text_of(v, ST(0), &text);
            unhandled(v, &text, 0, to == SUPERVISING);
        }
        POPN(1);
    } else if (state == PROMISE_RESOLVED && is_type(ST(0), T_PROMISE) &&
               INT_VAL(OBJ(ST(0))->f[PR_STATE]) == PROMISE_PENDING) {
        /* The answer is not known yet. Reply when it is. */
        PUSH(MK_INT(to));
        PUSH(MK_INT(id));
        PUSH(V_NIL);
        waiter_add(v, W_FORWARD);
    } else {
        if (state == PROMISE_RESOLVED && is_type(ST(0), T_PROMISE)) {
            Obj *q = OBJ(ST(0));
            state = (int)INT_VAL(q->f[PR_STATE]);
            ST(0) = q->f[PR_VALUE];
        }
        post_outcome(v, state, to, id);
    }
}

/*
 * A turn that took up a halted one (debug.c) owes its outcome to everyone
 * the halted turn owed. ST(0) is the outcome and stays.
 */
static void deliver_extra(Vat *v, int state)
{
    if (v->turn_extra == V_NIL)
        return;
    PUSH(v->turn_extra);
    v->turn_extra = V_NIL;
    size_t n = obj_size(OBJ(ST(0)));
    for (size_t i = 0; i < n; i++) {
        Obj *d = OBJ(OBJ(ST(0))->f[i]);
        Value promise = d->f[0];
        int to = (int)INT_VAL(d->f[1]);
        int64_t id = INT_VAL(d->f[2]);
        PUSH(ST(1));
        deliver(v, state, promise, to, id);
    }
    POPN(1);
}

/*
 * A turn from the queue has ended. Its value, or the error that ended it,
 * settles the promise the turn was run for: one in this vat, or one in the
 * vat that sent the message.
 */
static void finish_turn(Vat *v, SkepStatus st)
{
    int state = PROMISE_RESOLVED;
    PUSH(v->result);
    v->result = v->held;
    v->held = V_NIL;
    if (st == SKEP_ERROR) {
        ST(0) = error_object(v, v->err, v->trace, v->err_plain, v->err_kind);
        state = PROMISE_BROKEN;
    }
    Value promise = v->turn_promise;
    int to = v->turn_reply_vat;
    int64_t id = v->turn_reply_id;
    v->turn_promise = v->turn_what = V_NIL;
    v->turn_queued = 0;
    v->turn_reply_vat = -1;
    v->turn_reply_id = -1;

    PUSH(ST(0));
    deliver(v, state, promise, to, id);
    deliver_extra(v, state);
    POPN(1);
}

/* The same for a turn the host started, whose own outcome the host reads. */
static void finish_host_turn(Vat *v, SkepStatus st)
{
    int state = PROMISE_RESOLVED;
    if (v->turn_extra == V_NIL)
        return;
    PUSH(v->result);
    if (st == SKEP_ERROR) {
        ST(0) = error_object(v, v->err, v->trace, v->err_plain, v->err_kind);
        state = PROMISE_BROKEN;
    }
    deliver_extra(v, state);
    POPN(1);
}

/* ------------------------------------------------------------ halted turns */

/* A new array with the items of `array` but `item`; nil if none are left. */
Value array_without(Vat *v, Value array, Value item)
{
    size_t n = array == V_NIL ? 0 : obj_size(OBJ(array)), at = n;
    for (size_t i = 0; i < n; i++)
        if (OBJ(array)->f[i] == item)
            at = i;
    if (at == n)
        return array;
    if (n == 1)
        return V_NIL;
    PUSH(array);
    Obj *o = vat_alloc_values(v, T_ARRAY, n - 1);
    Obj *a = OBJ(ST(0));
    for (size_t i = 0; i + 1 < n; i++)
        o->f[i] = a->f[i < at ? i : i + 1];
    POPN(1);
    return VAL(o);
}

/*
 * End a halted turn: it will not go on. Everyone owed its outcome gets the
 * error that stopped it, as they would have then had the vat not halted.
 * ST(0) is the halted turn; it is popped. This may be called inside a turn,
 * so promises of this vat are settled from the queue and not here.
 */
static void halt_end(Vat *v)
{
    Obj *h = OBJ(ST(0));
    if (INT_VAL(h->f[H_STATE]) != HALT_HALTED) {
        POPN(1);
        return;
    }
    h->f[H_STATE] = MK_INT(HALT_ENDED);
    /* Its contexts are finished, as a return would leave them, so that a
     * block made in one of them cannot return into it. */
    for (Value c = h->f[H_CONTEXT]; c != V_NIL;) {
        Obj *o = OBJ(c);
        c = o->f[C_SENDER];
        o->f[C_PC] = MK_INT(-1);
        o->f[C_SENDER] = V_NIL;
    }
    h->f[H_CONTEXT] = V_NIL;
    Value rest = array_without(v, v->halted, ST(0));
    v->halted = rest;

    h = OBJ(ST(0));
    PUSH(h->f[H_MESSAGE]);
    PUSH(h->f[H_TRACE]);
    PUSH(h->f[H_SUMMARY]);
    PUSH(h->f[H_KIND]);
    Value error = error_from_parts(v);
    PUSH(error);
    PUSH(OBJ(ST(1))->f[H_OWED]); /* ST(0) owed, ST(1) the error, ST(2) it */
    OBJ(ST(2))->f[H_OWED] = V_NIL;
    size_t n = ST(0) == V_NIL ? 0 : obj_size(OBJ(ST(0)));
    for (size_t i = 0; i < n; i++) {
        Obj *d = OBJ(OBJ(ST(0))->f[i]);
        Value promise = d->f[0];
        int to = (int)INT_VAL(d->f[1]);
        int64_t id = INT_VAL(d->f[2]);
        if (promise != V_NIL) {
            queue_settle(v, promise, PROMISE_BROKEN, ST(1));
        } else if (id >= 0) {
            PUSH(ST(1));
            post_outcome(v, PROMISE_BROKEN, to, id);
        } else if (to != OWED_HOST) {
            ErrText text;
            err_text_of(v, ST(1), &text);
            unhandled(v, &text, 0, to == SUPERVISING);
        }
    }
    POPN(3);
}

/*
 * A turn failed in a vat that halts, and vat_run left its contexts in
 * place. Keep it as a halted turn: the contexts, the error, how the failed
 * instruction could be continued, and who is owed the outcome. They go on
 * waiting until the turn is taken up again or ended.
 */
static void park(Vat *v)
{
    int queued = v->turn_queued;
    size_t extra = v->turn_extra == V_NIL ? 0 : obj_size(OBJ(v->turn_extra));
    v->halting = 0;

    PUSH(VAL(vat_alloc_values(v, T_ARRAY, 1 + extra)));
    Obj *d = vat_alloc_values(v, T_ARRAY, 3);
    d->f[0] = queued ? v->turn_promise : V_NIL;
    d->f[1] = MK_INT(queued ? v->turn_reply_vat : OWED_HOST);
    d->f[2] = MK_INT(queued ? v->turn_reply_id : -1);
    OBJ(ST(0))->f[0] = VAL(d);
    for (size_t i = 0; i < extra; i++)
        OBJ(ST(0))->f[1 + i] = OBJ(v->turn_extra)->f[i];
    v->turn_extra = V_NIL;

    PUSH(str_new(v, v->err, strlen(v->err)));
    PUSH(str_new(v, v->trace, strlen(v->trace)));
    PUSH(str_new(v, v->err_plain, strlen(v->err_plain)));
    PUSH(sym_intern(v, v->err_kind, strlen(v->err_kind)));
    Obj *h = vat_alloc_values(v, T_HALT, H_SIZE);
    h->f[H_KIND] = ST(0);
    POPN(1);
    h->f[H_MESSAGE] = ST(2);
    h->f[H_TRACE] = ST(1);
    h->f[H_SUMMARY] = ST(0);
    h->f[H_OWED] = ST(3);
    h->f[H_CONTEXT] = v->ctx;
    h->f[H_STATE] = MK_INT(HALT_HALTED);
    h->f[H_RETRY_PC] = MK_INT(v->fail_retry_pc);
    h->f[H_RETRY_SP] = MK_INT(v->fail_retry_sp);
    h->f[H_BASE] = MK_INT(v->fail_base);
    h->f[H_NEXT] = MK_INT(v->fail_next);
    h->f[H_REASON] = MK_INT(v->halt_kind);
    if (v->fail_retry_pc >= 0) {
        /* Leave the context standing before what failed, so that what it
         * is about to do can be read from it. */
        OBJ(v->ctx)->f[C_PC] = MK_INT(v->fail_retry_pc);
        OBJ(v->ctx)->f[C_SP] = MK_INT(v->fail_retry_sp);
    }
    POPN(4);
    v->ctx = V_NIL;
    v->stepping = 0;
    v->step_armed = 0;

    PUSH(VAL(h));
    size_t n = v->halted == V_NIL ? 0 : obj_size(OBJ(v->halted));
    Obj *list = vat_alloc_values(v, T_ARRAY, n + 1);
    for (size_t i = 0; i < n; i++)
        list->f[i] = OBJ(v->halted)->f[i];
    list->f[n] = ST(0);
    v->halted = VAL(list);
    POPN(1);

    if (queued) {
        v->result = v->held;
        v->held = V_NIL;
        v->turn_promise = v->turn_what = V_NIL;
        v->turn_queued = 0;
        v->turn_reply_vat = -1;
        v->turn_reply_id = -1;
    }
    if (v->env->cfg.host.halted && v->halt_kind != HALT_BY_PAUSE) {
        vat_says(v);
        v->env->cfg.host.halted(v->env->cfg.host.ud, v->id, v->err,
                                  v->trace, !queued,
                                  v->halt_kind == HALT_BY_STEP);
        vat_said(v);
    }
}

/*
 * Stepping. A turn that went on from a halted one may have been told to
 * stop again once the running context is no deeper than step_depth. It is
 * run one unit of fuel at a time, which is one send or one turn of a loop,
 * and looked at after each. The interpreter is not involved: this is the
 * slicing it already does for fuel, with a slice of one.
 *
 * When the turn stops it is made ready to be kept: it stands before its
 * next instruction, so it can go on from there, and if that instruction is
 * a send it can also go on as if the send had answered a value.
 */
/* A message that vat `v` sent a while ago goes to the vat it is for
 * (`m->to`): after a slice on several threads, or after an attempt. If
 * that vat has ended since, the promise for its answer is broken, as it
 * is at once when the message is sent at once. With several threads the
 * lock is held. */
static void hand_over(Vat *v, Msg *m)
{
    int asked = m->kind == MSG_SEND && m->reply >= 0;
    int64_t reply = m->reply;
    if (!post_now(v->env, m->to, m) && asked && !v->ended) {
        PUSH(pending_take(v, reply));
        if (ST(0) == V_NIL) {
            POPN(1);
        } else {
            Value error = error_object(v, VAT_ENDED, "", VAT_ENDED, "ended");
            Value promise = ST(0);
            POPN(1);
            queue_settle(v, promise, PROMISE_BROKEN, error);
        }
    }
}

/* -------------------------------------------------------------- an attempt */

/*
 * An attempt is a change a vat makes to itself that is undone if what was
 * to hold afterwards does not (kernel/object.skep has the message, and
 * what is tried and when it is undone is Skep code). What the VM does is
 * three things.
 *
 * To begin one, it keeps the vat as it stands: its memory, its symbols
 * and the part of its record that says which objects it has and where
 * the turn is, as bytes that mean the same wherever they lie (snap.c),
 * in an object of the vat's own heap. So a vat in the middle of an
 * attempt is collected, saved with an environment and sliced like any other.
 * The bytes are taken with the turn standing where a port's answer is
 * awaited: `_AttemptBegin:` leaves the vat waiting, and it is here that
 * it is answered, with nil.
 *
 * To undo one, the vat's memory is replaced by what those bytes say, and
 * the turn stands again where it stood, waiting for the same answer. It
 * gets a different one this time: the reason, a string. Everything the
 * vat did in between is gone, because it was all in its heap (invariant
 * 4). What had left the heap had not left the vat: a message is not sent
 * inside an attempt but held (post), and so is the count of a reference
 * passed on or dropped (refs_post), and both are let go here. What does
 * leave is refused: a port not named when the attempt began, and what
 * changes another vat (prims.c). The mailbox is not the heap's either,
 * and is not touched: what others sent meanwhile is still to be read.
 *
 * To keep one is to forget the bytes; and if no attempt is open then,
 * what was held goes out, in the order it was sent.
 *
 * A turn cannot leave an attempt open. A block does not return past the
 * method that began one (interp.c); a turn inside one is not kept and
 * not stepped; and a turn that ends inside one all the same, because it
 * ran out of fuel, is undone back to the outermost and then fails as it
 * did.
 */
int attempt_refuses(Vat *v, const char *what)
{
    if (v->attempt == V_NIL)
        return 0;
    vat_error(v, KIND("attempt") "%s inside an attempt: that could not be undone", what);
    return 1;
}

/* May this port be asked now? Every attempt that is open must have
 * named it. */
int attempt_allows(Vat *v, Value port)
{
    int64_t id = INT_VAL(OBJ(port)->f[PORT_ID]);
    for (Value a = v->attempt; a != V_NIL; a = OBJ(a)->f[AT_OUTER]) {
        Value ports = OBJ(a)->f[AT_PORTS];
        size_t n = ports == V_NIL ? 0 : obj_size(OBJ(ports));
        size_t i = 0;
        while (i < n && INT_VAL(OBJ(OBJ(ports)->f[i])->f[PORT_ID]) != id)
            i++;
        if (i == n)
            return 0;
    }
    return 1;
}

/* Let go of what has been held since `msgs` messages and `notes` notes
 * were. */
static void held_drop(Vat *v, int64_t msgs, int64_t notes)
{
    Msg **m = &v->held_head, *last = NULL;
    for (int64_t i = 0; i < msgs && *m; i++) {
        last = *m;
        m = &(*m)->next;
    }
    while (*m) {
        Msg *gone = *m;
        *m = gone->next;
        free(gone);
        v->held_count--;
    }
    v->held_tail = last;
    RefNote **r = &v->heldref_head, *rlast = NULL;
    for (int64_t i = 0; i < notes && *r; i++) {
        rlast = *r;
        r = &(*r)->next;
    }
    while (*r) {
        RefNote *gone = *r;
        *r = gone->next;
        free(gone);
        v->heldref_count--;
    }
    v->heldref_tail = rlast;
}

/* The vat is going, or its memory is another's now: nothing is owed. */
void attempt_forget(Vat *v)
{
    held_drop(v, 0, 0);
    free(v->undo_why);
    v->undo_why = NULL;
    v->attempt = V_NIL;
}

/* `_AttemptBegin: ports`: see above. `ports` is nil or an array of the
 * ports this attempt may ask. */
int attempt_begin_prim(Vat *v, Value *res)
{
    Value ports = P_ARG(0);
    if (ports != V_NIL) {
        if (!is_type(ports, T_ARRAY)) {
            vat_error(v, KIND("argument") "an attempt is told the ports it may ask as an "
                         "array of them");
            return PRIM_FAIL;
        }
        for (size_t i = 0; i < obj_size(OBJ(ports)); i++)
            if (!is_type(OBJ(ports)->f[i], T_PORT)) {
                vat_error(v, KIND("argument") "an attempt is told the ports it may ask as "
                             "an array of them");
                return PRIM_FAIL;
            }
    }
    v->wait_request = ports;
    v->wait_name = V_NIL;
    v->wait_port = WAIT_ATTEMPT;
    v->waiting = 1;
    v->shown = 0;
    *res = V_NIL;
    return PRIM_OK;
}

/* `_AttemptUndo: why`: back to where the innermost attempt began. */
int attempt_undo_prim(Vat *v, Value *res)
{
    if (v->attempt == V_NIL) {
        vat_error(v, KIND("argument") "there is no attempt to undo");
        return PRIM_FAIL;
    }
    Value why = P_ARG(0);
    const char *text = "the attempt was undone";
    size_t n = strlen(text);
    if (is_str(why)) {
        text = bytes_ptr(OBJ(why));
        n = bytes_len(OBJ(why));
    }
    free(v->undo_why);
    v->undo_why = malloc(n + 1);
    if (!v->undo_why)
        vat_fatal("out of memory");
    memcpy(v->undo_why, text, n);
    v->undo_len = n;
    v->wait_request = V_NIL;
    v->wait_name = V_NIL;
    v->wait_port = WAIT_UNDO;
    v->waiting = 1;
    v->shown = 0;
    *res = V_NIL;
    return PRIM_OK;
}

/* `_AttemptKeep`: the innermost attempt is over, and what it did stays.
 * With none open any more, what was held goes out. */
int attempt_keep_prim(Vat *v, Value *res)
{
    if (v->attempt == V_NIL) {
        vat_error(v, KIND("argument") "there is no attempt to keep");
        return PRIM_FAIL;
    }
    v->attempt = OBJ(v->attempt)->f[AT_OUTER];
    *res = V_NIL;
    if (v->attempt != V_NIL)
        return PRIM_OK;
    Msg *m = v->held_head;
    RefNote *r = v->heldref_head;
    v->held_head = v->held_tail = NULL;
    v->heldref_head = v->heldref_tail = NULL;
    v->held_count = v->heldref_count = 0;
    if (v->env->threaded) {
        /* They join what this slice has sent, and go out with it. */
        while (m) {
            Msg *next = m->next;
            post(v, m->to, m);
            m = next;
        }
        while (r) {
            RefNote *next = r->next;
            r->next = NULL;
            if (v->outref_tail)
                v->outref_tail->next = r;
            else
                v->outref_head = r;
            v->outref_tail = r;
            r = next;
        }
        return PRIM_OK;
    }
    while (m) {
        Msg *next = m->next;
        hand_over(v, m);
        m = next;
    }
    while (r) {
        RefNote *next = r->next;
        refs_now(v->env, r);
        r = next;
    }
    return PRIM_OK;
}

/* The vat as it was when attempt `a` began, with the turn waiting again
 * for what `_AttemptBegin:` answers. */
static void attempt_back(Vat *v, Value a)
{
    int64_t msgs = INT_VAL(OBJ(a)->f[AT_MSGS]);
    int64_t notes = INT_VAL(OBJ(a)->f[AT_NOTES]);
    Obj *blob = OBJ(OBJ(a)->f[AT_BLOB]);
    /* The bytes are in the memory that is about to be replaced: it is
     * replaced by a new one, and the old let go after it has been read. */
    if (!snap_restore(v, bytes_ptr(blob), bytes_len(blob)))
        vat_fatal("an attempt's way back was not what was kept");
    held_drop(v, msgs, notes);
}

/* The vat waits for an attempt to begin or to be undone (run_one). */
static void attempt_serve(Vat *v)
{
    if (v->wait_port == WAIT_UNDO) {
        attempt_back(v, v->attempt);
        Value why = str_new(v, v->undo_why, v->undo_len);
        free(v->undo_why);
        v->undo_why = NULL;
        Obj *ctx = OBJ(v->ctx);
        ctx->f[INT_VAL(ctx->f[C_SP]) - 1] = why;
        v->waiting = 0;
        v->wait_request = V_NIL;
        return;
    }
    /* Collected first, so that what is kept is what the vat holds and
     * is laid out the same in every run. The bytes are taken before the
     * objects that keep them are made: they are no part of what is gone
     * back to. */
    vat_gc(v, 0);
    size_t n;
    char *bytes = snap_checkpoint(v, &n);
    Obj *blob = bytes_alloc(v, T_BYTES, n);
    memcpy(bytes_ptr(blob), bytes, n);
    free(bytes);
    PUSH(VAL(blob));
    Obj *a = vat_alloc_values(v, T_ARRAY, AT_SIZE);
    a->f[AT_OUTER] = v->attempt;
    a->f[AT_BLOB] = ST(0);
    a->f[AT_PORTS] = v->wait_request;
    a->f[AT_CTX] = v->ctx;
    a->f[AT_MSGS] = MK_INT(v->held_count);
    a->f[AT_NOTES] = MK_INT(v->heldref_count);
    POPN(1);
    v->attempt = VAL(a);
    v->waiting = 0;
    v->wait_request = V_NIL;
}

/* A turn has ended with an attempt open. Every one of them is undone,
 * and the turn fails: as it did, or for having ended there. */
static SkepStatus attempt_abandon(Vat *v, SkepStatus st)
{
    Value a = v->attempt;
    while (OBJ(a)->f[AT_OUTER] != V_NIL)
        a = OBJ(a)->f[AT_OUTER];
    attempt_back(v, a);
    free(v->undo_why);
    v->undo_why = NULL;
    v->ctx = V_NIL;
    v->waiting = 0;
    v->wait_request = V_NIL;
    v->halting = 0;
    if (st != SKEP_ERROR) {
        vat_error(v, KIND("attempt") "the turn ended inside an attempt, which was undone");
        v->trace[0] = 0;
    }
    return SKEP_ERROR;
}

static SkepStatus step_run(Vat *v, int64_t *fuel)
{
    for (;;) {
        if (*fuel <= 0)
            return SKEP_YIELD;
        int64_t one = 1;
        SkepStatus st = vat_run(v, &one);
        *fuel -= 1;
        if (st != SKEP_YIELD || v->ending)
            return st;
        Obj *c = OBJ(v->ctx);
        if (INT_VAL(c->f[C_DEPTH]) > v->step_depth)
            continue;
        if (v->attempt != V_NIL)
            continue; /* an attempt is one step: a turn is not kept in one */

        int64_t pc = INT_VAL(c->f[C_PC]), sp = INT_VAL(c->f[C_SP]);
        Obj *code = OBJ(OBJ(c->f[C_METHOD])->f[M_CODE]);
        const uint8_t *b = (const uint8_t *)bytes_ptr(code);
        v->fail_retry_pc = pc;
        v->fail_retry_sp = sp;
        v->fail_base = v->fail_next = -1;
        if (pc >= 0 && (size_t)pc + 3 < bytes_len(code) && b[pc] == OP_SEND) {
            v->fail_base = sp - b[pc + 2] - 1;
            v->fail_next = pc + 4;
        }
        vat_error(v, "stopped by a step");
        vat_build_trace(v);
        v->halt_kind = HALT_BY_STEP;
        v->halting = 1;
        return SKEP_ERROR;
    }
}

/*
 * A turn has used all the fuel a turn may use in this vat. It stops where
 * it stands, at a safepoint, and no onError: takes it: the turn is kept
 * if the vat keeps turns, and can then be sent on its way with a fresh
 * allowance; otherwise it ends as a turn that failed.
 */
static SkepStatus out_of_fuel(Vat *v)
{
    Obj *c = OBJ(v->ctx);
    int64_t pc = INT_VAL(c->f[C_PC]), sp = INT_VAL(c->f[C_SP]);
    Obj *code = OBJ(OBJ(c->f[C_METHOD])->f[M_CODE]);
    const uint8_t *b = (const uint8_t *)bytes_ptr(code);
    v->fail_retry_pc = pc;
    v->fail_retry_sp = sp;
    v->fail_base = v->fail_next = -1;
    if (pc >= 0 && (size_t)pc + 3 < bytes_len(code) && b[pc] == OP_SEND) {
        v->fail_base = sp - b[pc + 2] - 1;
        v->fail_next = pc + 4;
    }
    vat_error(v, KIND("limit") "the turn used all the fuel a turn may use in this vat (%lld)",
              (long long)v->turn_limit);
    vat_build_trace(v);
    v->halt_kind = HALT_BY_ERROR;
    v->nstack = 0;
    if (vat_keeps_turn(v))
        v->halting = 1;
    else
        v->ctx = V_NIL;
    return SKEP_ERROR;
}

/*
 * After a turn: a vat with a limit on its memory is measured, and one that
 * holds more than it may takes no more turns until someone resumes it. Its
 * supervisor, or the host, is told as of an error. It is measured only
 * once it has allocated an eighth of the limit since the last time, and
 * allocation is counted the same however the collector runs, so when this
 * happens does not depend on that.
 */
static void check_memory(Vat *v)
{
    if (!v->memory_limit || v->ended ||
        v->alloc_bytes - v->memory_checked < v->memory_limit / 8)
        return;
    v->memory_checked = v->alloc_bytes;
    vat_gc(v, 0);
    if (v->live_after_gc <= v->memory_limit)
        return;
    ErrText t;
    snprintf(t.message, sizeof t.message,
             "the vat holds %zu bytes, more than its limit of %zu, and has "
             "been stopped", v->live_after_gc, v->memory_limit);
    t.trace[0] = 0;
    snprintf(t.summary, sizeof t.summary,
             "the vat holds more than its limit and has been stopped");
    snprintf(t.kind, sizeof t.kind, "limit");
    v->stopped = 1;
    unhandled(v, &t, 0, 0);
}

/*
 * The same within a turn, asked by the interpreter at a safepoint when
 * alloc_bytes has come to memory_due: a turn that does not end would
 * otherwise take what memory the machine has. A turn may hold more than
 * the limit while it runs, up to twice as much: it is let come to its end,
 * and then the vat is stopped and its supervisor can give it more, with
 * nothing lost. Past that the turn is stopped where it is. Answers whether
 * it is, with the error set. Whether the vat still holds too much is
 * looked at after it as after any other.
 */
int vat_over_memory(Vat *v)
{
    if (!v->memory_limit) {
        v->memory_due = UINT64_MAX;
        return 0;
    }
    if (v->memory_due) {
        vat_gc(v, 0);
        if (v->live_after_gc / 2 > v->memory_limit) {
            vat_error(v, KIND("limit") "the turn was stopped: the vat holds %zu bytes, "
                         "more than twice its limit of %zu",
                      v->live_after_gc, v->memory_limit);
            return 1;
        }
    }
    v->memory_due = v->alloc_bytes + v->memory_limit / 8;
    return 0;
}

static int runnable(const Vat *v)
{
    if (v->ended || v->waiting)
        return 0;
    if (v->ctx != V_NIL || v->pending_error)
        return 1; /* a turn in progress is finished even if the vat is stopped */
    if (v->stopped)
        return 0;
    return v->q_head != V_NIL || v->in_head != NULL ||
           v->ends_seen != v->env->ends;
}

/* Every way out says how much fuel is left: a journal places what enters
 * the environment by the fuel used before it. */
#define LEAVE(status)                                                         \
    do {                                                                      \
        *fuel_left = fuel;                                                    \
        return (status);                                                      \
    } while (0)

/*
 * Run vat `v` for as long as `*fuel` lasts, or until its turn is over or
 * waits: start a turn if it is in none, run it, and settle what it came
 * to. What the caller is to do next:
 */
enum {
    R_AGAIN, /* run it again at once: it has taken up a turn to step */
    R_NEXT,  /* it is done for now: its turn is over, or waits, or there
                was nothing for it to do */
    R_YIELD, /* the fuel ran out with its turn unfinished */
    R_ENDED, /* it ended itself: nothing of the turn is kept */
    R_ERROR  /* a turn the host started has failed, or is kept for a
                debugger: the host is to hear of it now */
};

static int run_one(Vat *v, int64_t *fuel)
{
    if (v->ctx == V_NIL && !v->pending_error) {
        /* Starting a turn costs one unit, so that turns which make no
         * sends of their own cannot keep the host waiting for ever. */
        if (*fuel <= 0)
            return R_YIELD;
        (*fuel)--;
        if (!start_turn(v))
            return R_NEXT;
    }
    /* A turn with a limit is given no more fuel than it has left. */
    int64_t slice = *fuel;
    int limited = v->turn_limit > 0 && !v->stepping;
    if (limited && v->turn_limit - v->turn_used < slice)
        slice = v->turn_limit > v->turn_used ? v->turn_limit - v->turn_used
                                             : 0;
    int64_t given = slice;
    SkepStatus st = v->stepping ? step_run(v, &slice) : vat_run(v, &slice);
    *fuel -= given - slice;
    v->turn_used += given - slice;
    if (v->step_enter) {
        /* A halted turn has just been taken up to be stepped. It is
         * not waiting for anything: go round and step it. */
        v->step_enter = 0;
        v->waiting = 0;
        v->turn_used = 0;
        return R_AGAIN;
    }
    if (v->ending)
        return R_ENDED;
    if (st == SKEP_WAIT && v->wait_port <= WAIT_ATTEMPT) {
        /* It waits for nothing outside: an attempt begins or is undone
         * here, where the turn stands at a safepoint with a place for
         * the answer, and goes on at once. */
        attempt_serve(v);
        return R_AGAIN;
    }
    if (st == SKEP_YIELD) {
        if (!limited || v->turn_used < v->turn_limit)
            return R_YIELD;
        st = out_of_fuel(v);
    }
    if (st == SKEP_WAIT)
        return R_NEXT; /* others can run while this one waits */
    if (v->attempt != V_NIL)
        st = attempt_abandon(v, st);
    if (!v->halting) {
        /* The turn is over, and with it any stepping it was doing. */
        v->stepping = 0;
        v->step_armed = 0;
    }
    if (v->halting) {
        /* The turn is kept, and what it owes waits with it. */
        int queued = v->turn_queued;
        park(v);
        return queued ? R_NEXT : R_ERROR;
    }
    if (v->turn_queued) {
        finish_turn(v, st);
        check_memory(v);
        return R_NEXT;
    }
    finish_host_turn(v, st);
    check_memory(v);
    /* A turn the host started: the host reports its error. */
    return st == SKEP_ERROR ? R_ERROR : R_NEXT;
}

/* How much fuel a vat is given at a time: on one thread before the next
 * vat has its go, on several before a thread gives the lock a turn. */
#define SLICE 20000

SkepStatus env_run(SkepEnv *env, int64_t *fuel_left)
{
    int64_t fuel = *fuel_left;
    for (;;) {
        Vat *v = NULL;
        if (env->current >= 0) {
            v = env->vats[env->current];
        } else {
            int waiting = 0;
            for (int k = 1; k <= env->nvats && !v; k++) {
                Vat *c = env->vats[(env->last + k) % env->nvats];
                /* A vat that asked a port is the host's to answer when
                 * its go comes round again: every other vat that could
                 * run has had one go since it asked, a turn or a slice
                 * of one, and no more than that. If the host has no
                 * answer yet it leaves the vat waiting, and is not told
                 * of it again until nothing else can run. */
                if (c->waiting && !c->shown) {
                    c->shown = 1;
                    LEAVE(SKEP_WAIT);
                }
                if (runnable(c))
                    v = c;
            }
            if (!v) {
                for (int i = 0; i < env->nvats; i++) {
                    waiting |= env->vats[i]->waiting;
                    env->vats[i]->shown = env->vats[i]->waiting;
                }
                LEAVE(waiting ? SKEP_WAIT : SKEP_DONE);
            }
            env->current = env->last = v->id;
        }

        /*
         * A vat is run for a slice of its turn at a time. A turn that
         * needs more than a slice of fuel is set down when it has used
         * one, the other vats have their go, and it is taken up again
         * where it stopped when its go comes round: so one vat with
         * much to work out does not keep the rest waiting. Where a turn
         * is set down depends on the fuel the turn has used and on
         * nothing else, least of all on how the host slices its calls,
         * so a run is the same every time (invariant 5).
         */
        int64_t part = v->ctx == V_NIL ? SLICE : SLICE - v->turn_used % SLICE;
        int64_t give = fuel < part ? fuel : part;
        int64_t left = give;
        int r = run_one(v, &left);
        fuel -= give - left;
        if (r == R_AGAIN)
            continue;
        if (r == R_YIELD) {
            if (v->ctx != V_NIL && v->turn_used > 0 &&
                v->turn_used % SLICE == 0 && !v->stepping)
                env->current = -1; /* its slice is used: the next vat */
            if (fuel <= 0 || give == left)
                LEAVE(SKEP_YIELD); /* taken up again where it stopped */
            continue;
        }
        env->current = -1;
        if (r == R_ENDED)
            vat_finalize(v);
        if (r == R_ERROR)
            LEAVE(SKEP_ERROR);
    }
}

/* ----------------------------------------------------------------- threads */

/*
 * The same environment on several threads (SPEC.md, section 8, Threads). Each
 * thread, the caller's and the host's helpers alike, runs `work`: take
 * the lock, choose a vat nobody holds that has something to do, hold it,
 * give the lock up, run it for a slice of fuel, take the lock again, hand
 * on what it sent, let it go. The lock is never held while Skep code
 * runs. A vat is touched only by the thread that holds it; another vat
 * that wants to look at it waits until nobody does (vat_of).
 */
/* What vat `v` sent during the slice that has just ended goes to the
 * others. The lock is held, and this thread holds `v`. */
static void flush(Vat *v)
{
    Env *env = v->env;
    while (v->out_head) {
        Msg *m = v->out_head;
        v->out_head = m->next;
        hand_over(v, m);
    }
    v->out_tail = NULL;
    while (v->outref_head) {
        RefNote *n = v->outref_head;
        v->outref_head = n->next;
        refs_now(env, n);
    }
    v->outref_tail = NULL;
    env->messages += v->msgs_read;
    v->msgs_read = 0;
}

/* Has it something to do that a thread should take it up for? */
static int wanted(const Vat *v)
{
    if (v->taken || v->ended)
        return 0;
    return runnable(v) || v->end_asked || v->collect_asked;
}

/* The next vat in a ring that has something to do, or NULL. */
static Vat *ready_pop(Env *env, int which)
{
    while (env->ready[which].count) {
        Vat *c = env->vats[env->ready[which].at[env->ready[which].head]];
        env->ready[which].head =
            (env->ready[which].head + 1) & (env->ready[which].cap - 1);
        env->ready[which].count--;
        c->queued = 0;
        if (wanted(c))
            return c;
    }
    return NULL;
}

/* How many vats a thread takes at once, at most. */
#define BATCH 16

/*
 * What a thread takes next, into `held`; how many. Vats whose last slice
 * left them idle come first, and all of them at once: their turns are
 * taken to be short, they share one slice of fuel, and the lock is taken
 * once for all. Then one vat that used its slice up. So a vat that talks
 * is not kept waiting behind those that compute, however many of those
 * there are; one time in eight the order is the other way, so that those
 * that compute are not kept waiting for ever either.
 */
static int take(Env *env, Vat **held, unsigned turn)
{
    int n = 0;
    Vat *v;
    if (turn % 8 == 7 && (v = ready_pop(env, 1)) != NULL) {
        held[n++] = v;
        return n;
    }
    while (n < BATCH && (v = ready_pop(env, 0)) != NULL)
        held[n++] = v;
    if (n == 0 && (v = ready_pop(env, 1)) != NULL)
        held[n++] = v;
    return n;
}

/* What a thread has in hand: the vats it took, and how far it has come. */
typedef struct Hand {
    Vat *held[BATCH];
    int end[BATCH], collect[BATCH], go[BATCH], ran[BATCH];
    int n;
    int64_t fuel; /* what is left of the slice, for all of them together */
    int unrun;    /* the first there was no fuel for, or n */
    int out;      /* the one the fuel ran out in, or -1 */
    int error;    /* the last that ran is one the host is to hear of */
} Hand;

/*
 * The order of a run, for the journal.
 *
 * On several threads a vat does by itself what follows from what it is
 * given, as on one; what differs from run to run is the order in which
 * the vats touch what they share, which is all under the lock. Those
 * moments are few, and written down as they come they are the run:
 *
 *   O_TAKE  a thread takes vats, each with what is in its mailbox then,
 *           and so much fuel for all of them
 *   O_LOOK  a vat, in the middle of its slice, looks at another, or at
 *           which there are, or makes one, or writes to the host
 *   O_GIVE  a slice is over: what its vats sent is given to the others,
 *           and one that ended is gone
 *
 * To follow an order is to have as many threads do the same, each waiting
 * for its turn at every such moment and for nothing between them. So a
 * vat's turns are run by the same code either way, a rerun is about as
 * fast as the run was, and what comes out is the same to the byte.
 *
 * A moment is a number, the vat's (for O_TAKE: how many vats) times four
 * and the kind, seven bits to a byte, the lowest first; O_TAKE is followed
 * by the fuel and the vats, O_GIVE by the fuel that was left, which is how
 * a run that goes another way is noticed. All of it under the lock.
 */
enum { O_TAKE, O_LOOK, O_GIVE, O_OVER };

static void order_put(Env *env, uint64_t n)
{
    if (env->o_len + 10 > env->o_cap) {
        env->o_cap = env->o_cap ? env->o_cap * 2 : 1024;
        env->order = realloc(env->order, env->o_cap);
        if (!env->order)
            vat_fatal("out of memory");
    }
    while (n >= 0x80) {
        env->order[env->o_len++] = (uint8_t)(n | 0x80);
        n >>= 7;
    }
    env->order[env->o_len++] = (uint8_t)n;
}

/* The next number of the order that is followed; 0 when it ends early. */
static uint64_t order_get(Env *env)
{
    uint64_t n = 0;
    for (int shift = 0; shift < 64 && env->o_pos < env->o_len; shift += 7) {
        uint8_t b = env->order[env->o_pos++];
        n |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80))
            return n;
    }
    env->o_astray = 1;
    return 0;
}

static void order_take(Env *env, const Hand *b)
{
    order_put(env, (uint64_t)b->n << 2 | O_TAKE);
    order_put(env, (uint64_t)b->fuel);
    for (int i = 0; i < b->n; i++)
        order_put(env, (uint64_t)b->held[i]->id);
    env->o_takes++;
    if (++env->o_open > env->o_most)
        env->o_most = env->o_open;
}

static void order_give(Env *env, const Hand *b)
{
    order_put(env, (uint64_t)b->held[0]->id << 2 | O_GIVE);
    order_put(env, (uint64_t)(b->fuel > 0 ? b->fuel : 0));
    env->o_open--;
}

/* The run goes another way than the order says. From here on nobody waits
 * for a turn; what vats are in hand are brought to the end of their
 * slices, and env_follow says so. */
static void order_astray(Env *env)
{
    env->o_astray = 1;
    env->cfg.host.wake(env->cfg.host.ud);
}

/* On to the next moment, which someone may be waiting for. */
static void order_next(Env *env)
{
    env->o_kind = O_OVER;
    if (env->o_pos < env->o_len && !env->o_astray) {
        uint64_t n = order_get(env);
        env->o_kind = (int)(n & 3);
        env->o_vat = (int64_t)(n >> 2);
        env->o_fuel = env->o_kind == O_LOOK ? 0 : (int64_t)order_get(env);
        if (env->o_kind == O_OVER ||
            (env->o_kind != O_TAKE &&
             (env->o_vat >= env->nvats || !env->vats[env->o_vat]->lead)))
            env->o_astray = 1; /* it is nobody's turn */
    }
    env->cfg.host.wake(env->cfg.host.ud);
}

/* Is it this moment's turn? It will never be if it is another moment's of
 * the same hand, which is here; or if vats are to be taken and every
 * thread there is waits like this one. */
static int order_mine(Env *env, int kind, const Vat *v)
{
    if (env->o_astray)
        return 1;
    if (env->o_kind == kind && env->o_vat == v->id)
        return 1;
    if (env->o_kind == O_OVER ||
        (env->o_kind == O_TAKE ? env->o_waits >= env->o_width
                               : env->vats[env->o_vat]->lead == v->lead)) {
        order_astray(env);
        return 1;
    }
    return 0;
}

/* Wait for the turn of `v`. Its hand is at rest meanwhile, and can be
 * looked at. */
static void order_wait(Env *env, int kind, Vat *v)
{
    if (order_mine(env, kind, v))
        return;
    v->lead->resting = 1;
    env->o_waits++;
    env->cfg.host.wake(env->cfg.host.ud);
    while (!order_mine(env, kind, v))
        env->cfg.host.wait(env->cfg.host.ud);
    env->o_waits--;
    v->lead->resting = 0;
}

/* The vats the order says are taken now: 1 with the hand filled in, 0 if
 * one of them is still being made, -1 if there is no such vat to take. */
static int order_taken(Env *env, Hand *b)
{
    size_t pos = env->o_pos;
    if (env->o_vat < 1 || env->o_vat > BATCH || env->o_fuel < 1)
        return -1;
    b->n = (int)env->o_vat;
    b->fuel = env->o_fuel;
    int free_all = 1;
    for (int i = 0; i < b->n; i++) {
        uint64_t id = order_get(env);
        if (env->o_astray || id >= (uint64_t)env->nvats ||
            env->vats[id]->ended)
            return -1;
        b->held[i] = env->vats[id];
        for (int k = 0; k < i; k++)
            if (b->held[k] == b->held[i])
                return -1;
        if (b->held[i]->lead)
            return -1; /* it is in someone's hand */
        if (b->held[i]->taken)
            free_all = 0;
    }
    if (!free_all)
        env->o_pos = pos;
    return free_all;
}

/* A moment of the vat this thread runs, in the middle of its slice. */
void vat_turn(Vat *v)
{
    Env *env = v->env;
    vat_lock(v);
    if (env->recording)
        order_put(env, (uint64_t)v->id << 2 | O_LOOK);
    if (env->following) {
        order_wait(env, O_LOOK, v);
        order_next(env);
    }
}

void vat_says(Vat *v)
{
    if (v->env->recording || v->env->following)
        vat_turn(v);
}

void vat_said(Vat *v)
{
    if (v->env->recording || v->env->following)
        vat_unlock(v);
}

/* The vats in `b->held` are taken, for `b->fuel`. The lock is held. */
static void hand_take(Env *env, Hand *b)
{
    for (int i = 0; i < b->n; i++) {
        Vat *v = b->held[i];
        v->taken = 1;
        v->lead = b->held[0];
        b->end[i] = v->end_asked;
        b->collect[i] = v->collect_asked;
        v->collect_asked = 0;
        b->go[i] = runnable(v);
        b->ran[i] = R_NEXT;
        inbox_open(v);
    }
    b->unrun = b->n;
    b->out = -1;
    b->error = 0;
    env->t_active++;
    env->last = b->held[0]->id;
}

/* They are run, one after another. The lock is not held. */
static void hand_run(Hand *b)
{
    for (int i = 0; i < b->n && !b->error; i++) {
        Vat *v = b->held[i];
        if (b->end[i]) {
            b->ran[i] = R_ENDED;
            continue;
        }
        if (b->collect[i])
            vat_gc(v, 0);
        if (!b->go[i])
            continue;
        if (b->fuel <= 0) {
            b->unrun = i;
            break;
        }
        /* As many of its turns as the slice has fuel for: a vat with
         * a queue of short turns is not handed back after each. */
        for (;;) {
            int r = run_one(v, &b->fuel);
            b->ran[i] = r;
            if (r == R_AGAIN)
                continue;
            if (r == R_NEXT && b->fuel > 0 && v->ctx == V_NIL &&
                v->q_head != V_NIL && !v->stopped && !v->waiting &&
                !v->pending_error)
                continue;
            break;
        }
        if (b->ran[i] == R_ERROR)
            b->error = 1;
        if (b->fuel <= 0)
            b->out = i; /* the slice ended with this one */
    }
}

/* What they sent is given to the others, and they are let go. The lock
 * is held. */
static void hand_give(Env *env, Hand *b)
{
    for (int i = 0; i < b->n; i++) {
        Vat *v = b->held[i];
        inbox_close(v);
        if (b->ran[i] == R_ENDED || v->end_asked)
            vat_finalize(v);
        flush(v);
        v->taken = 0;
        v->lead = NULL;
        if (i < b->unrun)
            v->spent = i == b->out;
        if (wanted(v))
            ready_push(env, v);
    }
    env->t_active--;
}

static void work(void *arg)
{
    Env *env = arg;
    SkepHost *h = &env->cfg.host;
    int64_t most = env->cfg.slice > 0 ? env->cfg.slice : SLICE;
    Hand b;
    unsigned turn = 0;
    h->lock(h->ud);
    while (!env->t_stop) {
        b.n = take(env, b.held, turn++);
        if (!b.n && env->t_active == 0) {
            /* Nothing is ready and nobody is running who could make
             * something ready. Look once at every vat before believing
             * it, in case one came to have something to do by a way that
             * did not put it in a ring. */
            for (int i = 0; i < env->nvats; i++)
                if (wanted(env->vats[i]))
                    ready_push(env, env->vats[i]);
            b.n = take(env, b.held, 0);
            if (!b.n) {
                env->t_stop = 1;
                h->wake(h->ud);
                break;
            }
        }
        if (!b.n) {
            env->t_idle++;
            h->wait(h->ud);
            env->t_idle--;
            continue;
        }
        if (env->t_fuel <= 0) {
            for (int i = 0; i < b.n; i++)
                ready_push(env, b.held[i]);
            env->t_stop = 1;
            env->t_status = SKEP_YIELD;
            h->wake(h->ud);
            break;
        }
        b.fuel = env->t_fuel < most ? env->t_fuel : most;
        env->t_fuel -= b.fuel;
        if (env->recording)
            order_take(env, &b);
        hand_take(env, &b);
        /*
         * Something is left for another thread. One that waits is woken
         * for it. The host's threads are asked in, once in a call, only
         * when there has been more to do than one thread does in a
         * slice (t_long): for a few short turns it costs more to wake
         * the threads than to do the turns.
         */
        int left = env->ready[0].count + env->ready[1].count;
        if (left && env->t_idle)
            h->wake(h->ud);
        int help = left && !env->t_helping && env->t_long;
        if (help)
            env->t_helping = 1;
        h->unlock(h->ud);
        if (help)
            h->helpers(h->ud, work, env);

        hand_run(&b);

        h->lock(h->ud);
        if (env->recording)
            order_give(env, &b);
        hand_give(env, &b);
        env->t_fuel += b.fuel > 0 ? b.fuel : 0;
        if (b.fuel <= 0 && (b.unrun < b.n || left ||
                            env->ready[0].count + env->ready[1].count > 1))
            env->t_long = 1;
        if (b.error) {
            env->t_stop = 1;
            env->t_status = SKEP_ERROR;
        }
        /* Whoever waits to look at one of these vats can now, and
         * everyone is to hear of a stop. A thread waiting for work is
         * woken where the work is seen, above; and here, when this
         * thread has shown that it cannot do in a slice what it took. */
        if (env->t_lookers || env->t_stop || (b.unrun < b.n && env->t_idle))
            h->wake(h->ud);
    }
    h->unlock(h->ud);
}

/* A call on several threads is over, and there is one thread again. */
static SkepStatus threads_over(Env *env)
{
    /* What was asked of a vat that nobody then took up is done now, so
     * that nothing of this outlasts the call. */
    for (int i = 0; i < env->nvats; i++) {
        Vat *t = env->vats[i];
        if (t->ended)
            continue;
        if (t->end_asked) {
            vat_finalize(t);
            flush(t);
        } else if (t->collect_asked) {
            t->collect_asked = 0;
            vat_gc(t, 0);
        }
    }
    env->threaded = 0;
    /* On several threads the host is told of every vat that waits each
     * time a call ends, whichever way: no run is like another here, and
     * a vat that asks is answered a slice or two later. */
    for (int i = 0; i < env->nvats; i++)
        env->vats[i]->shown = env->vats[i]->waiting;
    if (env->t_status != SKEP_DONE)
        return (SkepStatus)env->t_status;
    for (int i = 0; i < env->nvats; i++)
        if (env->vats[i]->waiting)
            return SKEP_WAIT;
    return SKEP_DONE;
}

static SkepStatus env_run_threads(SkepEnv *env, int64_t *fuel_left)
{
    SkepHost *h = &env->cfg.host;
    env->threaded = 1;
    env->t_fuel = *fuel_left;
    env->t_stop = 0;
    env->t_status = SKEP_DONE;
    env->t_active = 0;
    env->t_helping = 0;
    env->t_long = 0;
    env->t_idle = 0;
    env->t_lookers = 0;
    /* Every vat is looked at once; from here on a vat is ready when
     * something happens to it. One that an earlier call left in the
     * middle of a turn, or with turns queued, says what `t_long` says:
     * the host gives its fuel a call at a time, and the threads are not
     * to be found out again in each. */
    env->ready[0].head = env->ready[0].count = 0;
    env->ready[1].head = env->ready[1].count = 0;
    for (int i = 0; i < env->nvats; i++) {
        Vat *t = env->vats[i];
        t->queued = 0;
        t->spent = runnable(t) && (t->ctx != V_NIL || t->q_head != V_NIL);
        if (t->spent)
            env->t_long = 1;
        ready_push(env, t);
    }
    /* A turn that an earlier call left unfinished is simply a vat with
     * something to do. */
    env->current = -1;
    env->recording = env->journaling && !env->replaying;
    env->o_len = 0;
    env->o_open = env->o_most = 0;
    env->o_takes = 0;
    work(env);
    if (env->t_helping)
        h->rest(h->ud);
    SkepStatus st = threads_over(env);
    *fuel_left = env->t_fuel;
    if (env->recording) {
        env->recording = 0;
        if (env->o_len)
            journal_note(env, J_ORDER, env->o_most, st, env->o_takes,
                         env->order, env->o_len);
    }
    return st;
}

/*
 * The same call again: every thread takes what the order says is taken
 * next, when it has come to that, and gives when it is that hand's turn.
 */
static void follow(void *arg)
{
    Env *env = arg;
    SkepHost *h = &env->cfg.host;
    Hand b;
    h->lock(h->ud);
    while (!env->o_astray && env->o_kind != O_OVER) {
        /* A vat that is to be taken may still be in the making. */
        int r = env->o_kind == O_TAKE ? order_taken(env, &b) : 0;
        if (r < 0)
            order_astray(env);
        if (r <= 0) {
            if (!env->o_astray)
                h->wait(h->ud);
            continue;
        }
        hand_take(env, &b);
        order_next(env);
        h->unlock(h->ud);
        hand_run(&b);
        h->lock(h->ud);
        order_wait(env, O_GIVE, b.held[0]);
        if (env->o_fuel != (b.fuel > 0 ? b.fuel : 0))
            order_astray(env);
        hand_give(env, &b);
        if (b.error)
            env->t_status = SKEP_ERROR;
        order_next(env);
    }
    h->unlock(h->ud);
}

#define MOST_TAKERS (1 << 20)

const char *env_follow(Env *env, const char *order, size_t len, int width,
                         int status)
{
    SkepHost *h = &env->cfg.host;
    if (!h->lock || !h->unlock || !h->wait || !h->wake || !h->helpers ||
        !h->rest)
        return "it was run on several threads, and there is one here";
    env->threaded = 1;
    env->following = 1;
    env->o_astray = 0;
    env->o_waits = 0;
    env->o_width = width > 1 ? MOST_TAKERS : 1; /* until it is known */
    env->t_status = SKEP_DONE;
    env->t_active = env->t_lookers = 0;
    env->ready[0].head = env->ready[0].count = 0;
    env->ready[1].head = env->ready[1].count = 0;
    for (int i = 0; i < env->nvats; i++)
        env->vats[i]->queued = 0;
    env->current = -1;
    uint8_t *mine = env->order;
    size_t mine_len = env->o_len;
    env->order = (uint8_t *)(uintptr_t)order; /* read, never written */
    env->o_len = len;
    env->o_pos = 0;
    h->lock(h->ud);
    order_next(env);
    h->unlock(h->ud);
    const char *why = NULL;
    if (width > 1) {
        int others = h->helpers(h->ud, follow, env);
        h->lock(h->ud);
        env->o_width = 1 + others;
        if (1 + others < width) {
            why = "it was run on more threads than there are here";
            order_astray(env);
        }
        h->wake(h->ud);
        h->unlock(h->ud);
    }
    follow(env);
    if (width > 1)
        h->rest(h->ud);
    env->following = 0;
    env->order = mine;
    env->o_len = mine_len;
    if (!env->o_astray && env->t_status == SKEP_DONE && status == SKEP_YIELD)
        env->t_status = SKEP_YIELD; /* the fuel of the call was spent */
    SkepStatus st = threads_over(env);
    if (why)
        return why;
    return env->o_astray || (int)st != status
               ? "the vats did not do what they did in that order"
               : NULL;
}

SkepStatus skep_env_run(SkepEnv *env, int64_t fuel)
{
    int64_t left = fuel;
    /* On several threads if the host asked for them and lends them. A
     * journal places what enters the environment by the fuel used before it
     * when there was one thread, and by the order of the run when there
     * were several. */
    const SkepHost *h = &env->cfg.host;
    int threads = env->cfg.threads > 1 && h->lock && h->unlock && h->wait &&
                  h->wake && h->helpers && h->rest;
    SkepStatus st = threads ? env_run_threads(env, &left)
                            : env_run(env, &left);
    if (!threads && env->journaling && !env->replaying) {
        env->ran = 1;
        env->ran_status = (int)st;
        env->ran_fuel += (uint64_t)(fuel - left);
    }
    return st;
}

/* -------------------------------------------------------------- primitives */

/* `receiver <- message` compiles to this, with the selector and an array
 * of the arguments. It answers a promise at once. */
int vat_eventual_send(Vat *v, Value *res)
{
    if (!is_type(P_ARG(0), T_SYMBOL) || !is_type(P_ARG(1), T_ARRAY)) {
        vat_error(v, KIND("argument") "an eventual send needs a symbol and an array");
        return PRIM_FAIL;
    }
    PUSH(promise_new(v));
    PUSH(P_RECV);
    PUSH(P_ARG(0));
    PUSH(P_ARG(1));
    PUSH(ST(3));
    if (dispatch(v, 1, 0) < 0) {
        POPN(1);
        return PRIM_FAIL;
    }
    *res = ST(0);
    POPN(1);
    return PRIM_OK;
}

/* The same send when its promise would be thrown away: none is made, and
 * the other side sends no answer. */
int vat_eventual_tell(Vat *v, Value *res)
{
    if (!is_type(P_ARG(0), T_SYMBOL) || !is_type(P_ARG(1), T_ARRAY)) {
        vat_error(v, KIND("argument") "an eventual send needs a symbol and an array");
        return PRIM_FAIL;
    }
    PUSH(P_RECV);
    PUSH(P_ARG(0));
    PUSH(P_ARG(1));
    PUSH(V_NIL);
    if (dispatch(v, 1, 0) < 0)
        return PRIM_FAIL;
    *res = V_NIL;
    return PRIM_OK;
}

static int handler_ok(Value x)
{
    return x == V_NIL ||
           (is_type(x, T_BLOCK) &&
            INT_VAL(OBJ(OBJ(x)->f[B_METHOD])->f[M_NARGS]) <= 1);
}

/*
 * `aPromise _PromiseWhen: ifResolved Broken: ifBroken` arranges for one of
 * the two blocks to run, in a turn of its own, once the promise is settled.
 * Either may be nil. It answers a promise for what the block answers; an
 * outcome with no block to handle it becomes that promise's outcome.
 */
int vat_promise_when(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_PROMISE)) {
        vat_error(v, KIND("argument") "not a promise");
        return PRIM_FAIL;
    }
    if (!handler_ok(P_ARG(0)) || !handler_ok(P_ARG(1))) {
        vat_error(v, KIND("argument") "a promise is handled by a block that takes its value, "
                     "or nothing");
        return PRIM_FAIL;
    }
    PUSH(promise_new(v));
    int state = (int)INT_VAL(OBJ(P_RECV)->f[PR_STATE]);
    if (state == PROMISE_PENDING) {
        PUSH(P_RECV);
        PUSH(P_ARG(0));
        PUSH(P_ARG(1));
        PUSH(ST(3));
        waiter_add(v, W_REACT);
    } else {
        Value block = state == PROMISE_RESOLVED ? P_ARG(0) : P_ARG(1);
        Value value = OBJ(P_RECV)->f[PR_VALUE];
        if (block == V_NIL) {
            queue_settle(v, ST(0), state, value);
        } else {
            Value answer = ST(0);
            PUSH(block);
            PUSH(value);
            PUSH(V_NIL);
            PUSH(answer);
            queue_push(v, Q_REACT, -1, -1);
        }
    }
    *res = ST(0);
    POPN(1);
    return PRIM_OK;
}

/* --------------------------------------------------------- vats as objects */

/*
 * The primitives below let Skep code see and control a vat it holds as an
 * object. They read the other vat's record and queue directly. That is
 * sound while one thread runs every vat, since the other vat is then
 * between turns or waiting; with several threads these become requests.
 */

/*
 * Promises that Skep code settles. `aResolver _ResolverPromise` answers a
 * new promise that remembers the object it was made for, and
 * `aResolver _Resolver: aPromise Settle: broken With: value` settles it if
 * the receiver is that very object. So holding a promise gives no way to
 * settle it, and neither does an object that inherits from its resolver.
 * It is settled as an answer from another vat would settle it: in order,
 * from the vat's queue.
 */
int resolver_promise_prim(Vat *v, Value *res)
{
    Value p = promise_new(v);
    OBJ(p)->f[PR_KEY] = P_RECV;
    *res = p;
    return PRIM_OK;
}

int resolver_settle_prim(Vat *v, Value *res)
{
    Value p = P_ARG(0);
    if (!is_type(p, T_PROMISE) || OBJ(p)->f[PR_KEY] != P_RECV) {
        vat_error(v, KIND("argument") "this resolver has settled its promise already, or "
                     "the promise is not its own");
        return PRIM_FAIL;
    }
    if (P_ARG(1) != V_TRUE) {
        OBJ(p)->f[PR_KEY] = V_NIL;
        queue_settle(v, p, PROMISE_RESOLVED, P_ARG(2));
    } else {
        char why[512];
        if (is_error(v, P_ARG(2))) {
            OBJ(p)->f[PR_KEY] = V_NIL;
            queue_settle(v, p, PROMISE_BROKEN, P_ARG(2));
            *res = P_RECV;
            return PRIM_OK;
        }
        if (!is_str(P_ARG(2))) {
            vat_error(v, KIND("argument") "a promise is broken with a string that says why, "
                         "or with an error");
            return PRIM_FAIL;
        }
        copy_text(why, sizeof why, P_ARG(2), "");
        OBJ(p)->f[PR_KEY] = V_NIL;
        Value error = error_object(v, why, "", why, "error");
        queue_settle(v, P_ARG(0), PROMISE_BROKEN, error);
    }
    *res = P_RECV;
    return PRIM_OK;
}

/* A vat that was being made is whole: anyone may take it now, or look
 * at it, and may have been waiting to. */
static void let_go(Env *env, Vat *nv)
{
    nv->taken = 0;
    ready_push(env, nv);
    if (env->t_lookers || env->following)
        env->cfg.host.wake(env->cfg.host.ud);
}

static Value vat_object(Vat *v, int id)
{
    Obj *o = vat_alloc_values(v, T_VAT, VAT_SIZE);
    o->f[VAT_ID] = MK_INT(id);
    return VAL(o);
}

/*
 * May a thread be running this vat? A thread takes several vats at once
 * and runs one of them at a time, so none of those taken with the vat
 * that asks is being run, and none of those whose thread waits here.
 */
static int at_work(const Vat *t, const Vat *mine)
{
    const Vat *lead = t->lead ? t->lead : t;
    return t->taken && lead != mine && !lead->resting;
}

/* The vat a vat object stands for, or NULL with the error set. */
static Vat *vat_of(Vat *v, Value x)
{
    if (!is_type(x, T_VAT)) {
        vat_error(v, KIND("argument") "not a vat: ask traits vat for the current one, or "
                     "start one");
        return NULL;
    }
    int64_t id = INT_VAL(OBJ(x)->f[VAT_ID]);
    Env *env = v->env;
    vat_lock(v);
    if (id < 0 || id >= env->nvats) {
        vat_unlock(v);
        vat_error(v, KIND("argument") "there is no such vat");
        return NULL;
    }
    Vat *t = env->vats[id];
    if (!env->threaded || t == v) {
        vat_unlock(v);
        return t;
    }
    /*
     * Another vat, which another thread may be running. Wait until
     * nobody is, and keep the lock so that nobody starts to: the
     * primitive then reads the vat's record and memory where they stand,
     * and may change the record, not the memory. The interpreter gives
     * the lock up when the primitive is over (vat_looked). While this
     * vat waits it is at rest inside a primitive, with everything in its
     * heap, and so is every vat its thread took with it, so they can be
     * looked at in turn: two vats that look at each other do not wait
     * for ever.
     */
    SkepHost *h = &env->cfg.host;
    Vat *mine = v->lead ? v->lead : v;
    int turn = env->following;
    if (at_work(t, mine) || (turn && !order_mine(env, O_LOOK, v))) {
        mine->resting = 1;
        if (env->t_lookers || turn)
            h->wake(h->ud); /* one of them may be waiting for this vat */
        env->t_lookers++;
        env->o_waits++;
        while ((turn && !order_mine(env, O_LOOK, v)) || at_work(t, mine))
            h->wait(h->ud);
        env->o_waits--;
        env->t_lookers--;
        mine->resting = 0;
    }
    if (env->recording)
        order_put(env, (uint64_t)v->id << 2 | O_LOOK);
    if (turn)
        order_next(env);
    v->looked = t;
    return t;
}

/*
 * `_VatStart: anObject Supervisor: s` starts a vat whose first object is a
 * copy of anObject and of everything it is made of, and answers the vat.
 * From then on the two vats share nothing. `s` is nil, an object of this
 * vat, or a far reference: whoever is to be told of errors in the new vat
 * that no one took.
 */
int vat_start_prim(Vat *v, Value *res)
{
    Value sup = P_ARG(1);
    if (!is_type(P_ARG(0), T_SLOTS)) {
        vat_error(v, KIND("argument") "a vat is started from an object");
        return PRIM_FAIL;
    }
    if (sup != V_NIL && !is_type(sup, T_SLOTS) && !is_type(sup, T_FAR)) {
        vat_error(v, KIND("argument") "a supervisor is an object, or a far reference to one");
        return PRIM_FAIL;
    }
    Wire w;
    memset(&w, 0, sizeof w);
    PUSH(P_ARG(0));
    int r = wire_encode(v, &w, WIRE_COPY);
    POPN(1);
    if (r < 0) {
        wire_free(&w);
        return PRIM_FAIL;
    }
    char err[300];
    size_t heap = v->env->cfg.heap_bytes;
    Vat *nv = vat_create(v->env, v,
                         heap && heap < SPAWN_HEAP ? heap : SPAWN_HEAP,
                         P_ARG(2) == V_TRUE, err, sizeof err);
    if (!nv) {
        wire_free(&w);
        vat_error(v, "a vat could not be started: %.200s", err);
        return PRIM_FAIL;
    }
    /* What its starter is held to, it is held to. */
    nv->turn_limit = v->turn_limit;
    nv->memory_limit = v->memory_limit;
    nv->memory_checked = nv->alloc_bytes;
    /* On several threads the new vat is in the table already, held by
     * this thread until it is whole. What making it sends (a reference
     * passed on to it is counted) is sent by this vat. */
    vat_push(nv, wire_decode(nv, w.p, w.n, w.memo));
    wire_free(&w);
    vat_export(nv); /* its first export, number 1: see vat_root_prim */
    nv->nstack--;

    sup = P_ARG(1);
    if (is_type(sup, T_FAR)) {
        nv->sup_vat = (int)INT_VAL(OBJ(sup)->f[FAR_VAT]);
        nv->sup_id = INT_VAL(OBJ(sup)->f[FAR_ID]);
        /* The record now refers to it by number: never to be given up. */
        refs_post(v, nv->sup_vat, nv->sup_id, REF_PIN);
    } else if (sup != V_NIL) {
        PUSH(sup);
        nv->sup_id = vat_export(v);
        nv->sup_vat = v->id;
        POPN(1);
    }
    if (v->env->threaded) {
        /* What the new vat noted for others while it was made goes out
         * with this vat's own, and the vat is let go. */
        if (nv->outref_head) {
            if (v->outref_tail)
                v->outref_tail->next = nv->outref_head;
            else
                v->outref_head = nv->outref_head;
            v->outref_tail = nv->outref_tail;
            nv->outref_head = nv->outref_tail = NULL;
        }
        vat_lock(v);
        let_go(v->env, nv);
        vat_unlock(v);
    }
    *res = vat_object(v, nv->id);
    return PRIM_OK;
}

/*
 * In a vat that has just been copied from another: what the copy must
 * not do in the other's name. A promise there may have someone in a
 * third vat waiting for its outcome, under a number that vat gave; the
 * outcome is the original's to send, once. A turn that halted there owes
 * its outcome to whoever asked, likewise. So the copy's promises forget
 * such waiters and its halted turns are over. Every object is looked at,
 * alive or not: the copy has not been collected yet.
 */
static void fork_disown(Vat *nv)
{
    for (uint8_t *scan = nv->space; scan < nv->top;) {
        Obj *o = (Obj *)scan;
        int type = obj_type(o);
        if (type == T_PROMISE) {
            Value keep = V_NIL;
            for (Value w = o->f[PR_FIRST]; w != V_NIL;) {
                Obj *wo = OBJ(w);
                Value next = wo->f[W_NEXT];
                if (INT_VAL(wo->f[W_KIND]) == W_FORWARD) {
                    if (keep == V_NIL)
                        o->f[PR_FIRST] = next;
                    else
                        OBJ(keep)->f[W_NEXT] = next;
                } else {
                    keep = w;
                }
                w = next;
            }
            o->f[PR_LAST] = keep;
        } else if (type == T_HALT &&
                   INT_VAL(o->f[H_STATE]) == HALT_HALTED) {
            o->f[H_STATE] = MK_INT(HALT_ENDED);
        }
        scan += 8 * (1 + obj_size(o));
    }
}

/*
 * `aVat _VatFork: x` answers a new vat that is a copy of aVat as it
 * stands: every object aVat holds, each referring to the others as it
 * did, and nothing of what aVat was doing or had still to do. The copy
 * has no turn, an empty queue and an empty mailbox; nobody refers to
 * anything in it but its first object, which is the copy of `x`: an
 * object or a block of aVat when aVat is the vat that asks, a far
 * reference into aVat from anywhere else, or nil for the object aVat was
 * started from. The limits of aVat are the copy's until someone changes
 * them. Nothing of aVat is changed: its memory is read where it lies,
 * which is why this is no message to it.
 *
 * What the copy holds of other vats it holds in its own right: each far
 * reference in it is counted where it leads. What it does not take over
 * is what aVat owes or is owed (fork_disown, and the table of promises
 * waiting on other vats, which the copy starts without: those promises
 * stay as they are in it, since the answers go to aVat).
 */
int vat_fork_prim(Vat *v, Value *res)
{
    Env *env = v->env;
    Value at = P_ARG(0);
    int mine = is_type(P_RECV, T_VAT) &&
               INT_VAL(OBJ(P_RECV)->f[VAT_ID]) == v->id;
    if (is_type(P_RECV, T_VAT) && at != V_NIL &&
        (mine ? !is_type(at, T_SLOTS) && !is_type(at, T_BLOCK)
              : !is_type(at, T_FAR))) {
        vat_error(v, mine ? "the copy of a vat starts from an object or a "
                            "block of that vat"
                          : "the copy of another vat starts from a far "
                            "reference into that vat, or from its first "
                            "object when none is given");
        return PRIM_FAIL;
    }
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    if (t->ended) {
        vat_error(v, KIND("ended") "the vat has ended: there is nothing to copy");
        return PRIM_FAIL;
    }
    if (t->attempt != V_NIL) {
        vat_error(v, "the vat is in the middle of an attempt: it is copied "
                     "when it has kept that or undone it");
        return PRIM_FAIL;
    }
    /* Where the copy starts: a value of the vat copied. */
    at = P_ARG(0);
    Value start = at;
    if (at == V_NIL) {
        if (t->id == 0) {
            vat_error(v, "the main vat was not started from an object: say "
                         "which of its objects the copy starts from, as in "
                         "'fork: anObject'");
            return PRIM_FAIL;
        }
        start = OBJ(t->exports)->f[0];
    } else if (t != v) {
        int64_t id = INT_VAL(OBJ(at)->f[FAR_ID]);
        if (INT_VAL(OBJ(at)->f[FAR_VAT]) != t->id || id < 1 ||
            (start = vat_exported(t, id)) == V_NIL ||
            (!is_type(start, T_SLOTS) && !is_type(start, T_BLOCK))) {
            vat_error(v, "the copy of another vat starts from a far "
                         "reference to an object or a block of that vat");
            return PRIM_FAIL;
        }
    }
    /* On several threads the lock is held if the vat is another's
     * (vat_of), and stays so until the primitive is over: that vat is
     * read while nobody runs it. A vat that copies itself holds it too:
     * what is noted in other vats below belongs to this moment. */
    if (t == v)
        vat_lock(v);
    Vat *nv = vat_create_empty(env, v);
    if (!nv) {
        vat_error(v, "a vat could not be started: out of memory");
        return PRIM_FAIL;
    }
    if (!snap_copy_vat(t, nv, &start))
        vat_fatal("a vat's memory points outside the vat");
    fork_disown(nv);
    vat_push(nv, start);
    /* Collected, the copy is laid out as what it holds decides and not
     * as the vat it came from happened to be. It has no table of far
     * references yet, so nothing is told that one was dropped. */
    vat_settle(nv);
    fars_rebuild(nv);
    /* The references it holds into other vats are counted there now,
     * before the vat copied can give its own up: said later, by this
     * vat's slice ending, the count could have reached nothing first. */
    vat_lock(v);
    for (size_t i = 0; i < nv->capfars; i++)
        if (nv->fars[i]) {
            const Obj *o = OBJ(nv->fars[i]);
            if (INT_VAL(o->f[FAR_WEIGHT]) > 0) {
                RefNote *n = malloc(sizeof *n);
                if (!n)
                    vat_fatal("out of memory");
                n->next = NULL;
                n->vat = (int)INT_VAL(o->f[FAR_VAT]);
                n->id = INT_VAL(o->f[FAR_ID]);
                n->delta = INT_VAL(o->f[FAR_WEIGHT]);
                refs_now(env, n);
            }
        }
    vat_unlock(v);
    vat_export(nv); /* its first export, number 1: see vat_root_prim */
    nv->nstack--;
    if (env->threaded) {
        vat_lock(v);
        let_go(env, nv);
        vat_unlock(v);
    }
    *res = vat_object(v, nv->id);
    return PRIM_OK;
}

int vat_current_prim(Vat *v, Value *res)
{
    *res = vat_object(v, v->id);
    return PRIM_OK;
}

/* The vats that have not ended, or those of them that vat `starter` started. */
static int vat_list(Vat *v, Value *res, int starter)
{
    Env *env = v->env;
    /* Which there are is read in one go, under the lock when the environment
     * is on several threads; a vat that starts or ends after that is
     * not in the answer, or still is. */
    vat_turn(v);
    int all = env->nvats;
    size_t n = 0;
    int *ids = malloc(((size_t)all + 1) * sizeof *ids);
    if (!ids)
        vat_fatal("out of memory");
    for (int i = 0; i < all; i++)
        if (!env->vats[i]->ended &&
            (starter < 0 || env->vats[i]->starter == starter))
            ids[n++] = i;
    vat_unlock(v);
    PUSH(VAL(vat_alloc_values(v, T_ARRAY, n)));
    for (size_t k = 0; k < n; k++) {
        Value o = vat_object(v, ids[k]);
        OBJ(ST(0))->f[k] = o;
    }
    free(ids);
    *res = ST(0);
    POPN(1);
    return PRIM_OK;
}

/* `aPort _EnvironmentVats`: every vat of the environment that has not ended.
 * Who has a vat has all that is in it, so this is for who was handed the
 * environment: the receiver is the host's port of that name, which no program
 * can make. */
int vat_all_prim(Vat *v, Value *res)
{
    size_t n_name = sizeof SKEP_ENVIRONMENT_PORT - 1;
    Obj *name = is_type(P_RECV, T_PORT) ? OBJ(OBJ(P_RECV)->f[PORT_NAME]) : NULL;
    if (!name || bytes_len(name) != n_name ||
        memcmp(bytes_ptr(name), SKEP_ENVIRONMENT_PORT, n_name) != 0) {
        vat_error(v, KIND("refused") "every vat is for who holds the "
                                     "environment: `environment vats`, at "
                                     "the top level");
        return PRIM_FAIL;
    }
    return vat_list(v, res, -1);
}

/* `aVat _VatStarted`: the vats it started, or had copied, that have not ended.
 * It may have ended itself. */
int vat_started_prim(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_VAT)) {
        vat_error(v, "not a vat");
        return PRIM_FAIL;
    }
    return vat_list(v, res, (int)INT_VAL(OBJ(P_RECV)->f[VAT_ID]));
}

/* The object a vat was started from: the object itself when asked from
 * inside that vat, a far reference from anywhere else, nil for the main
 * vat, which was not started from one. */
int vat_root_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    if (t->id == 0) {
        *res = V_NIL;
    } else if (t == v) {
        *res = OBJ(v->exports)->f[0];
    } else {
        *res = far_make(v, t->id, 1, 0); /* its first export is never given up */
    }
    return PRIM_OK;
}

/* `aVat _VatTraits`: the object named traits there, which leads to all that
 * is built in: a reference under number 0, which every vat answers to and
 * no table holds. Whoever has the vat may look into it and change it (it
 * could end it, or copy it and look at the copy). */
int vat_traits_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    *res = t == v ? v->wk[WK_TRAITS] : far_make(v, t->id, 0, 0);
    return PRIM_OK;
}

/* The selectors of what a vat has still to do, in the order it will do
 * them, gathered as text so that nothing here depends on either heap
 * staying put. A block waiting to react to a promise shows as value:. */
typedef struct Names {
    char *p;
    size_t n, cap;
    size_t count;
} Names;

static void names_add(Names *ns, const char *s, size_t len)
{
    if (len > 255)
        len = 255;
    if (ns->n + len + 1 > ns->cap) {
        size_t cap = ns->cap ? ns->cap * 2 : 256;
        while (cap < ns->n + len + 1)
            cap *= 2;
        char *q = realloc(ns->p, cap);
        if (!q)
            vat_fatal("out of memory");
        ns->p = q;
        ns->cap = cap;
    }
    ns->p[ns->n++] = (char)len;
    memcpy(ns->p + ns->n, s, len);
    ns->n += len;
    ns->count++;
}

static void mail_names(const Msg *m, Names *ns)
{
    for (; m; m = m->next) {
        if (m->kind == MSG_FAILED) {
            names_add(ns, "failed:in:", 10);
        } else if (m->kind == MSG_SEND && m->len >= 10 && m->data[5] == 'y') {
            /* The bytes begin: array of 2, then the selector as a symbol. */
            uint32_t len;
            memcpy(&len, m->data + 6, sizeof len);
            if (10 + (size_t)len <= m->len)
                names_add(ns, (const char *)m->data + 10, len);
        }
    }
}

static void queue_names(const Vat *by, const Vat *t, Names *ns)
{
    for (Value node = t->q_head; node != V_NIL; node = OBJ(node)->f[Q_NEXT]) {
        Obj *n = OBJ(node);
        int kind = (int)INT_VAL(n->f[Q_KIND]);
        if (kind == Q_SEND || kind == Q_ARRIVED)
            names_add(ns, bytes_ptr(OBJ(n->f[Q_B])), bytes_len(OBJ(n->f[Q_B])));
        else if (kind == Q_REACT)
            names_add(ns, "value:", 6);
    }
    /* What a slice was given and has not read comes before what has come
     * in since; and of that a vat that asks about itself sees nothing, as
     * it is given nothing (inbox_open). */
    mail_names(t->got_head, ns);
    if (t != by || !by->env->threaded)
        mail_names(t->in_head, ns);
}

static Value intern_copy(Vat *v, Value sym)
{
    char buf[256];
    size_t n = bytes_len(OBJ(sym));
    if (n > sizeof buf)
        n = sizeof buf;
    memcpy(buf, bytes_ptr(OBJ(sym)), n);
    return sym_intern(v, buf, n);
}

/*
 * `aVat _VatInfo: #what` answers one fact about a vat:
 *
 *   id         its number in the environment
 *   state      #running (it is the one asking), #waiting (for a port),
 *              #stopped, #busy (it has work), #idle, or #ended
 *   doing      the selector of the message it is in the middle of, or nil
 *   waitingOn  the name of the port it asked, or nil
 *   queue      the selectors of the messages waiting, in order
 *   queued     how many there are
 *   turns      how many turns it has run
 *   heapUsed, heapSize   bytes
 *   exports    how many of its objects other vats can refer to
 *   pending    how many of its promises wait on another vat
 *   supervisor who is told of its errors, or nil for the host
 *   halts      whether it keeps a turn that an error stops
 *   halted     how many such turns it is keeping
 */
int vat_info_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    if (!is_type(P_ARG(0), T_SYMBOL)) {
        vat_error(v, KIND("argument") "a vat is asked about itself with a symbol");
        return PRIM_FAIL;
    }
    const char *what = bytes_ptr(OBJ(P_ARG(0)));
    size_t wn = bytes_len(OBJ(P_ARG(0)));
#define IS(name) (wn == sizeof(name) - 1 && memcmp(what, name, wn) == 0)
    if (IS("id")) {
        *res = MK_INT(t->id);
    } else if (IS("state")) {
        const char *s = t->ended                               ? "ended"
                        : t == v                               ? "running"
                        : t->waiting                           ? "waiting"
                        : t->stopped                           ? "stopped"
                        : t->ctx != V_NIL || t->q_head != V_NIL ||
                                  t->in_head != NULL || t->got_head != NULL
                            ? "busy"
                            : "idle";
        *res = sym_intern(v, s, strlen(s));
    } else if (IS("doing")) {
        *res = t->turn_what == V_NIL    ? V_NIL
               : t->turn_what == V_TRUE ? sym_intern(v, "value:", 6)
                                        : intern_copy(v, t->turn_what);
    } else if (IS("waitingOn")) {
        *res = t->waiting && t->wait_name != V_NIL ? intern_copy(v, t->wait_name)
                                                   : V_NIL;
    } else if (IS("queue") || IS("queued")) {
        Names ns;
        memset(&ns, 0, sizeof ns);
        if (!t->ended)
            queue_names(v, t, &ns);
        if (IS("queued")) {
            *res = MK_INT((int64_t)ns.count);
        } else {
            PUSH(VAL(vat_alloc_values(v, T_ARRAY, ns.count)));
            size_t at = 0;
            for (size_t i = 0; i < ns.count; i++) {
                size_t len = (unsigned char)ns.p[at];
                Value s = sym_intern(v, ns.p + at + 1, len);
                OBJ(ST(0))->f[i] = s;
                at += 1 + len;
            }
            *res = ST(0);
            POPN(1);
        }
        free(ns.p);
    } else if (IS("turns")) {
        *res = MK_INT((int64_t)t->turn_count);
    } else if (IS("collections")) {
        *res = MK_INT((int64_t)t->gc_count);
    } else if (IS("heapUsed")) {
        *res = MK_INT((int64_t)(t->top - t->space));
    } else if (IS("heapSize")) {
        *res = MK_INT((int64_t)t->space_size);
    } else if (IS("exports")) {
        *res = MK_INT(t->ended ? 0 : exports_live(t));
    } else if (IS("pending")) {
        int64_t n = 0;
        size_t cap = t->pending == V_NIL ? 0 : obj_size(OBJ(t->pending)) / 2;
        for (size_t i = 0; i < cap; i++)
            n += is_type(OBJ(t->pending)->f[2 * i], T_PROMISE);
        *res = MK_INT(n);
    } else if (IS("supervisor")) {
        if (t->ended || t->sup_vat < 0) {
            *res = V_NIL;
        } else if (t->sup_vat == v->id) {
            *res = OBJ(v->exports)->f[t->sup_id - 1];
        } else {
            *res = far_make(v, t->sup_vat, t->sup_id, 0);
        }
    } else if (IS("halts")) {
        *res = t->halts ? V_TRUE : V_FALSE;
    } else if (IS("halted")) {
        *res = MK_INT(t->ended || t->halted == V_NIL
                          ? 0
                          : (int64_t)obj_size(OBJ(t->halted)));
    } else if (IS("attempts")) {
        int64_t n = 0;
        if (!t->ended)
            for (Value a = t->attempt; a != V_NIL; a = OBJ(a)->f[AT_OUTER])
                n++;
        *res = MK_INT(n);
    } else if (IS("owning")) {
        *res = MK_BOOL(t->may_own || t->shared_len == 0);
    } else if (IS("spared")) {
        *res = MK_BOOL(t->spared);
    } else if (IS("sharing")) {
        *res = MK_BOOL(t->shared_len != 0);
    } else if (IS("turnLimit")) {
        *res = t->turn_limit > 0 ? MK_INT(t->turn_limit) : V_NIL;
    } else if (IS("memoryLimit")) {
        *res = t->memory_limit ? MK_INT((int64_t)t->memory_limit) : V_NIL;
    } else {
        vat_error(v, KIND("argument") "a vat cannot be asked for '%.60s'", what);
        return PRIM_FAIL;
    }
#undef IS
    return PRIM_OK;
}

/* `anObject _OutsideRefs`: how many references other vats have to it or
 * are being sent; 0 for none, nil if they are not counted (the first object
 * of a vat, a supervisor), which is one that is never given up. What a
 * vat does when an object of its own is of use to nobody outside is up to
 * Skep code. */
int vat_outside_refs_prim(Vat *v, Value *res)
{
    *res = MK_INT(0);
    for (int64_t i = 0; i < v->nexports; i++)
        if (OBJ(v->exports)->f[i] == P_RECV && P_RECV != V_NIL) {
            Value n = OBJ(v->export_refs)->f[i];
            *res = IS_INT(n) && INT_VAL(n) < 0 ? V_NIL : n;
            break;
        }
    return PRIM_OK;
}

/* `aVat _VatLimit: #turn To: n`, or #memory: a whole number above zero, or
 * nil for no limit. */
int vat_limit_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    Value n = P_ARG(1);
    if (!is_type(P_ARG(0), T_SYMBOL) ||
        (n != V_NIL && (!IS_INT(n) || INT_VAL(n) <= 0))) {
        vat_error(v, KIND("argument") "a limit is a whole number above zero, or nil for none");
        return PRIM_FAIL;
    }
    int64_t limit = n == V_NIL ? 0 : INT_VAL(n);
    int turn = bytes_len(OBJ(P_ARG(0))) == 4;
    /* A vat gives another no more than it may use itself. */
    int64_t own = turn ? v->turn_limit : (int64_t)v->memory_limit;
    if (t != v && own > 0 && (limit == 0 || limit > own))
        limit = own;
    if (turn) {
        t->turn_limit = limit;
    } else {
        t->memory_limit = (size_t)limit;
        t->memory_checked = t->alloc_bytes;
        t->memory_due = 0;
    }
    *res = P_RECV;
    return PRIM_OK;
}

/* `aVat _VatCollect`: collect its memory now; answers what is then in use. */
int vat_collect_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    /* Another vat's memory is its holder's to move. On several threads
     * it is asked to collect, and does when it is next taken up; the
     * answer is then what it holds now. */
    if (t != v && v->env->threaded && !t->ended)
        t->collect_asked = 1;
    else if (!t->ended)
        vat_gc(t, 0);
    *res = MK_INT(t->ended ? 0 : (int64_t)(t->top - t->space));
    return PRIM_OK;
}

/* A stopped vat starts no new turn. Messages for it wait. A turn it is in
 * the middle of, waiting for a port, is finished when the answer comes. */
int vat_stop_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    if (!t->ended)
        t->stopped = 1;
    *res = P_RECV;
    return PRIM_OK;
}

int vat_resume_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    t->stopped = 0;
    *res = P_RECV;
    return PRIM_OK;
}

/*
 * End a vat. Its memory is given back and whatever it was doing or had
 * still to do is dropped. Messages sent to it from now on are dropped too,
 * and every promise that was waiting on it is broken. A vat that ends
 * itself stops at this point: the rest of the turn does not run.
 */
int vat_end_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    if (t->id == 0) {
        vat_error(v, "the main vat cannot be ended");
        return PRIM_FAIL;
    }
    *res = V_NIL;
    if (t == v)
        v->ending = v->waiting = 1; /* leave the interpreter now */
    else if (v->env->threaded)
        t->end_asked = !t->ended; /* whoever holds it next ends it */
    else if (!t->ended)
        vat_finalize(t);
    return PRIM_OK;
}

/* `aVat _VatSupervisor: s` changes who is told of its errors. */
int vat_supervisor_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    Value sup = P_ARG(0);
    if (!t)
        return PRIM_FAIL;
    if (sup != V_NIL && !is_type(sup, T_SLOTS) && !is_type(sup, T_FAR)) {
        vat_error(v, KIND("argument") "a supervisor is an object, or a far reference to one");
        return PRIM_FAIL;
    }
    if (sup == V_NIL) {
        t->sup_vat = -1;
    } else if (is_type(sup, T_FAR)) {
        t->sup_vat = (int)INT_VAL(OBJ(sup)->f[FAR_VAT]);
        t->sup_id = INT_VAL(OBJ(sup)->f[FAR_ID]);
        refs_post(v, t->sup_vat, t->sup_id, REF_PIN);
    } else {
        PUSH(sup);
        t->sup_id = vat_export(v);
        t->sup_vat = v->id;
        POPN(1);
    }
    *res = P_RECV;
    return PRIM_OK;
}

/* `aVat _VatHalts: aBoolean`: whether it keeps a turn an error stops. */
int vat_halts_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    if (P_ARG(0) != V_TRUE && P_ARG(0) != V_FALSE) {
        vat_error(v, KIND("argument") "haltOnError: takes true or false");
        return PRIM_FAIL;
    }
    if (!t->ended)
        t->halts = P_ARG(0) == V_TRUE;
    *res = P_RECV;
    return PRIM_OK;
}

/*
 * `aVat _VatSpare: aBoolean`: whether it is left out of collecting at
 * every allocation, where the program was asked for that (a way of
 * testing the VM). It changes when the vat collects and nothing that the
 * vat does.
 */
int vat_spare_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    if (P_ARG(0) != V_TRUE && P_ARG(0) != V_FALSE) {
        vat_error(v, KIND("argument") "spare: takes true or false");
        return PRIM_FAIL;
    }
    if (!t->ended)
        t->spared = P_ARG(0) == V_TRUE;
    *res = P_RECV;
    return PRIM_OK;
}

/*
 * `aVat _VatHalted`: its halted turns, oldest first. They are objects of
 * that vat's heap, so only code running in it can be handed them; from
 * outside, ask an object that lives there.
 */
int vat_halted_prim(Vat *v, Value *res)
{
    Vat *t = vat_of(v, P_RECV);
    if (!t)
        return PRIM_FAIL;
    if (t != v) {
        vat_error(v, "a vat's halted turns can be held only by code running "
                     "in it: ask an object there for them");
        return PRIM_FAIL;
    }
    size_t n = v->halted == V_NIL ? 0 : obj_size(OBJ(v->halted));
    Obj *copy = vat_alloc_values(v, T_ARRAY, n);
    for (size_t i = 0; i < n; i++)
        copy->f[i] = OBJ(v->halted)->f[i];
    *res = VAL(copy);
    return PRIM_OK;
}

/* `aHaltedTurn _HaltEnd`: it will not go on; see halt_end. */
int halt_end_prim(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_HALT) ||
        INT_VAL(OBJ(P_RECV)->f[H_STATE]) != HALT_HALTED) {
        vat_error(v, KIND("argument") "this is not a turn that is halted");
        return PRIM_FAIL;
    }
    PUSH(P_RECV);
    halt_end(v);
    *res = V_NIL;
    return PRIM_OK;
}

/*
 * image.c - many vats in one image: mailboxes, promises and the scheduler.
 *
 * An image owns a set of vats. A vat runs one turn at a time, to the end:
 * a turn is one message being answered, or one block reacting to a promise.
 * What a vat has still to do is a queue in its own heap. What other vats
 * have sent it waits in its mailbox as bytes (wire.c) until the vat is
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

/* ------------------------------------------------------------------ image */

SkepImage *skep_image_new(const SkepConfig *cfg, char *err, size_t errlen)
{
    Image *img = calloc(1, sizeof *img);
    if (!img)
        return NULL;
    if (cfg)
        img->cfg = *cfg;
    img->current = img->last = -1;
    if (!vat_create(img, img->cfg.heap_bytes, err, errlen)) {
        template_free(img->prelude);
        free(img->vats);
        free(img);
        return NULL;
    }
    return img;
}

void skep_image_free(SkepImage *img)
{
    if (!img)
        return;
    for (int i = 0; i < img->nvats; i++)
        vat_destroy(img->vats[i]);
    template_free(img->prelude);
    free(img->vats);
    free(img);
}

SkepVat *skep_image_main(SkepImage *img) { return img->vats[0]; }

SkepVat *skep_image_waiting(SkepImage *img)
{
    for (int i = 0; i < img->nvats; i++)
        if (img->vats[i]->waiting)
            return img->vats[i];
    return NULL;
}

void skep_image_stats(SkepImage *img, SkepStats *out)
{
    memset(out, 0, sizeof *out);
    for (int i = 0; i < img->nvats; i++) {
        Vat *v = img->vats[i];
        out->gc_count += v->gc_count;
        out->sends += v->send_count;
        out->cache_hits += v->ic_hits;
        out->instructions += v->instr_count;
        out->yields += v->yield_count;
        out->allocated_bytes += v->alloc_bytes;
        out->heap_used += (size_t)(v->top - v->space);
        out->heap_size += v->space_size;
        out->turns += v->turn_count;
    }
    out->vats = (uint64_t)img->nvats;
    out->messages = img->messages;
}

/* -------------------------------------------------------------- mailboxes */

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

/* Returns 0, having dropped the message, if there is no such vat. */
static int post(Image *img, int to, Msg *m)
{
    if (to < 0 || to >= img->nvats) {
        free(m);
        return 0;
    }
    Vat *t = img->vats[to];
    if (t->in_tail)
        t->in_tail->next = m;
    else
        t->in_head = m;
    t->in_tail = m;
    return 1;
}

/* --------------------------------------------------- queues and promises */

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
 * the other vat is given the index. A free entry holds the index of the
 * next free one. ST(0) is the promise and stays.
 */
static int64_t pending_add(Vat *v)
{
    if (v->pending_free < 0) {
        size_t old = v->pending == V_NIL ? 0 : obj_size(OBJ(v->pending));
        size_t cap = old ? old * 2 : 8;
        Obj *a = vat_alloc_values(v, T_ARRAY, cap);
        if (old)
            memcpy(a->f, OBJ(v->pending)->f, old * sizeof(Value));
        for (size_t i = old; i < cap; i++)
            a->f[i] = MK_INT(i + 1 < cap ? (int64_t)(i + 1) : -1);
        v->pending = VAL(a);
        v->pending_free = (int64_t)old;
    }
    int64_t id = v->pending_free;
    Obj *a = OBJ(v->pending);
    v->pending_free = INT_VAL(a->f[id]);
    a->f[id] = ST(0);
    return id;
}

static Value pending_take(Vat *v, int64_t id)
{
    if (v->pending == V_NIL || id < 0 ||
        (size_t)id >= obj_size(OBJ(v->pending)))
        return V_NIL;
    Obj *a = OBJ(v->pending);
    Value p = a->f[id];
    if (!is_type(p, T_PROMISE))
        return V_NIL;
    a->f[id] = MK_INT(v->pending_free);
    v->pending_free = id;
    return p;
}

/* An error as Skep code sees it. ST(2) message, ST(1) trace, ST(0) summary,
 * all strings; they are popped. */
static Value error_from_strings(Vat *v)
{
    size_t n = obj_size(OBJ(v->wk[WK_ERROR_PROTO]));
    Obj *e = vat_alloc_values(v, T_SLOTS, n);
    memcpy(e->f, OBJ(v->wk[WK_ERROR_PROTO])->f, n * sizeof(Value));
    e->f[2] = ST(2);
    e->f[3] = ST(1);
    e->f[4] = ST(0);
    POPN(3);
    return VAL(e);
}

/* The text must not be in the heap. */
static Value error_object(Vat *v, const char *message, const char *trace,
                          const char *summary)
{
    PUSH(str_new(v, message, strlen(message)));
    PUSH(str_new(v, trace, strlen(trace)));
    PUSH(str_new(v, summary, strlen(summary)));
    return error_from_strings(v);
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
 * its three strings and is an error object again on the other side.
 */
static void post_outcome(Vat *v, int state, int to, int64_t id)
{
    Wire w;
    memset(&w, 0, sizeof w);
    if (state == PROMISE_RESOLVED && wire_encode(v, &w, WIRE_MESSAGE) < 0) {
        /* The answer cannot travel. Say that instead. */
        wire_free(&w);
        ST(0) = error_object(v, v->err, "", v->err_plain);
        state = PROMISE_BROKEN;
    }
    if (state == PROMISE_BROKEN) {
        wire_array(&w, 3);
        for (int i = 0; i < 3; i++) {
            Value part = is_type(ST(0), T_SLOTS) && obj_size(OBJ(ST(0))) >= 5
                             ? OBJ(ST(0))->f[2 + i]
                             : V_NIL;
            if (is_type(part, T_STRING))
                wire_text(&w, 's', bytes_ptr(OBJ(part)), bytes_len(OBJ(part)));
            else
                wire_text(&w, 's', "an error", i == 1 ? 0 : 8);
        }
    }
    post(v->image, to,
         msg_new(state == PROMISE_RESOLVED ? MSG_RESOLVE : MSG_BREAK, v->id,
                 id, -1, &w));
    wire_free(&w);
    POPN(1);
}

/*
 * Send a message, eventually. ST(3) is the receiver, ST(2) the selector,
 * ST(1) the arguments and ST(0) a promise for the answer, or nil if no one
 * wants it. All four are popped.
 *
 *   an object of this vat     the message joins this vat's queue
 *   a far reference           it is written out and put in the other vat's
 *                             mailbox; the promise waits in the pending table
 *   a pending promise         it waits there, and is sent to whatever the
 *                             promise is resolved with
 *   a broken promise          the answer is broken in the same way
 *
 * If the message cannot be written out, the error is raised here when
 * `raise` is set (returning -1), and breaks the answer otherwise.
 */
static int dispatch(Vat *v, int raise)
{
    for (;;) {
        Value target = ST(3);
        if (is_type(target, T_PROMISE)) {
            Obj *p = OBJ(target);
            int state = (int)INT_VAL(p->f[PR_STATE]);
            if (state == PROMISE_PENDING) {
                waiter_add(v, W_MESSAGE);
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
            queue_push(v, Q_SEND, -1, -1);
            return 0;
        }

        Wire w;
        memset(&w, 0, sizeof w);
        wire_array(&w, 2);
        wire_text(&w, 'y', bytes_ptr(OBJ(ST(2))), bytes_len(OBJ(ST(2))));
        PUSH(ST(1));
        int r = wire_encode(v, &w, WIRE_MESSAGE);
        POPN(1);
        const char *problem = NULL;
        if (r < 0) {
            problem = v->err;
        } else {
            Obj *far = OBJ(ST(3));
            int to = (int)INT_VAL(far->f[FAR_VAT]);
            int64_t there = INT_VAL(far->f[FAR_ID]);
            int64_t reply = ST(0) == V_NIL ? -1 : pending_add(v);
            if (!post(v->image, to, msg_new(MSG_SEND, v->id, there, reply, &w))) {
                if (reply >= 0)
                    pending_take(v, reply);
                vat_error(v, "the vat this reference points into is gone");
                problem = v->err;
            }
        }
        wire_free(&w);
        if (!problem) {
            POPN(4);
            return 0;
        }
        if (raise || ST(0) == V_NIL) {
            POPN(4);
            return -1;
        }
        Value error = error_object(v, v->err, "", v->err_plain);
        Value answer = ST(0);
        POPN(4);
        queue_settle(v, answer, PROMISE_BROKEN, error);
        return -1;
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
                                 "a promise was resolved with itself");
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
            if (resolved) {
                PUSH(value);
                PUSH(a);
                PUSH(b);
                PUSH(c);
                dispatch(v, 0);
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

/* ------------------------------------------------------------------ turns */

/* Read the mailbox into the queue. */
static void drain(Vat *v)
{
    while (v->in_head) {
        Msg *m = v->in_head;
        v->in_head = m->next;
        if (!v->in_head)
            v->in_tail = NULL;
        v->image->messages++;
        Value x = wire_decode(v, m->data, m->len, m->memo);

        if (m->kind == MSG_SEND) {
            Value target = m->target >= 1 && m->target <= v->nexports
                               ? OBJ(v->exports)->f[m->target - 1]
                               : V_NIL;
            Obj *pair = OBJ(x);
            PUSH(target);
            PUSH(pair->f[0]);
            PUSH(pair->f[1]);
            if (!is_type(target, T_PROMISE)) {
                PUSH(V_NIL);
                queue_push(v, Q_SEND, m->from, m->reply);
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
                dispatch(v, 0);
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
                ST(0) = promise;
                PUSH(a);
                PUSH(b);
                PUSH(c);
                Value error = error_from_strings(v);
                promise = ST(0);
                POPN(1);
                queue_settle(v, promise, PROMISE_BROKEN, error);
            }
        }
        free(m);
    }
}

/*
 * Take the next thing off the vat's queue and set up a context for it.
 * Returns 0 if there was nothing that needs code to run.
 *
 * A message is delivered by `traits vat deliver:to:with:`, a prelude method
 * that performs it, so a delivered message goes through exactly the lookup
 * and the hooks an ordinary send does.
 */
static int start_turn(Vat *v)
{
    drain(v);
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
        v->turn_queued = 1;
        v->turn_promise = n->f[Q_PROMISE];
        v->turn_reply_vat = (int)INT_VAL(n->f[Q_REPLY_VAT]);
        v->turn_reply_id = INT_VAL(n->f[Q_REPLY_ID]);
        v->turn_count++;
        v->err[0] = 0;
        v->trace[0] = 0;
        v->ctx = V_NIL;
        PUSH(node);
        Obj *c;
        if (kind == Q_SEND) {
            PUSH(v->wk[WK_VAT]);
            PUSH(v->wk[WK_TURN]);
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
        ST(0) = error_object(v, v->err, v->trace, v->err_plain);
        state = PROMISE_BROKEN;
    }
    Value promise = v->turn_promise;
    int to = v->turn_reply_vat;
    int64_t id = v->turn_reply_id;
    v->turn_promise = V_NIL;
    v->turn_queued = 0;
    v->turn_reply_vat = -1;
    v->turn_reply_id = -1;

    if (promise != V_NIL) {
        Value value = ST(0);
        POPN(1);
        PUSH(promise);
        PUSH(value);
        settle(v, state);
    } else if (id < 0) {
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

static int runnable(const Vat *v)
{
    return !v->waiting && (v->ctx != V_NIL || v->pending_error ||
                           v->q_head != V_NIL || v->in_head != NULL);
}

SkepStatus skep_image_run(SkepImage *img, int64_t fuel)
{
    for (;;) {
        Vat *v = NULL;
        if (img->current >= 0) {
            v = img->vats[img->current];
        } else {
            int waiting = 0;
            for (int k = 1; k <= img->nvats && !v; k++) {
                Vat *c = img->vats[(img->last + k) % img->nvats];
                if (runnable(c))
                    v = c;
            }
            if (!v) {
                for (int i = 0; i < img->nvats; i++)
                    waiting |= img->vats[i]->waiting;
                return waiting ? SKEP_WAIT : SKEP_DONE;
            }
            img->current = img->last = v->id;
        }

        if (v->ctx == V_NIL && !v->pending_error) {
            /* Starting a turn costs one unit, so that turns which make no
             * sends of their own cannot keep the host waiting for ever. */
            if (fuel <= 0)
                return SKEP_YIELD;
            fuel--;
            if (!start_turn(v)) {
                img->current = -1;
                continue;
            }
        }
        SkepStatus st = vat_run(v, &fuel);
        if (st == SKEP_YIELD)
            return SKEP_YIELD;
        img->current = -1;
        if (st == SKEP_WAIT)
            continue; /* others can run while this one waits */
        if (v->turn_queued)
            finish_turn(v, st);
        else if (st == SKEP_ERROR)
            return SKEP_ERROR; /* a turn the host started; it reports it */
    }
}

/* ------------------------------------------------------------- primitives */

/* `receiver <- message` compiles to this, with the selector and an array
 * of the arguments. It answers a promise at once. */
int vat_eventual_send(Vat *v, Value *res)
{
    if (!is_type(P_ARG(0), T_SYMBOL) || !is_type(P_ARG(1), T_ARRAY)) {
        vat_error(v, "an eventual send needs a symbol and an array");
        return PRIM_FAIL;
    }
    PUSH(promise_new(v));
    PUSH(P_RECV);
    PUSH(P_ARG(0));
    PUSH(P_ARG(1));
    PUSH(ST(3));
    if (dispatch(v, 1) < 0) {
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
        vat_error(v, "an eventual send needs a symbol and an array");
        return PRIM_FAIL;
    }
    PUSH(P_RECV);
    PUSH(P_ARG(0));
    PUSH(P_ARG(1));
    PUSH(V_NIL);
    if (dispatch(v, 1) < 0)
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
        vat_error(v, "not a promise");
        return PRIM_FAIL;
    }
    if (!handler_ok(P_ARG(0)) || !handler_ok(P_ARG(1))) {
        vat_error(v, "a promise is handled by a block that takes its value, "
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

/*
 * `_VatSpawn: anObject` starts a vat whose first object is a copy of
 * anObject and of everything it is made of, and answers a far reference to
 * that copy. From then on the two vats share nothing.
 */
int vat_spawn(Vat *v, Value *res)
{
    if (!is_type(P_ARG(0), T_SLOTS)) {
        vat_error(v, "a vat is started from an object");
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
    size_t heap = v->image->cfg.heap_bytes;
    Vat *nv = vat_create(v->image, heap && heap < SPAWN_HEAP ? heap : SPAWN_HEAP,
                         err, sizeof err);
    if (!nv) {
        wire_free(&w);
        vat_error(v, "a vat could not be started: %.200s", err);
        return PRIM_FAIL;
    }
    vat_push(nv, wire_decode(nv, w.p, w.n, w.memo));
    wire_free(&w);
    int64_t id = vat_export(nv);
    nv->nstack--;

    Obj *far = vat_alloc_values(v, T_FAR, FAR_SIZE);
    far->f[FAR_VAT] = MK_INT(nv->id);
    far->f[FAR_ID] = MK_INT(id);
    *res = VAL(far);
    return PRIM_OK;
}

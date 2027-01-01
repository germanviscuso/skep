/*
 * snap.c - an image written out, and read back.
 *
 * A running environment is its vats, and between two calls of skep_env_run a
 * vat is nothing but its memory and the record that goes with it: by
 * invariant 4 no turn, however far along, keeps anything on the C stack.
 * So saving is writing each vat's record and memory as they stand, and
 * loading is reading them and moving the pointers to where the memory now
 * lies, as for the boot image (heap.c). A pointer leads into the vat's own
 * memory or into the built-in objects every vat shares, and nowhere else.
 *
 * In the file every pointer says the same thing whatever process wrote it:
 * a vat's own memory lies at AT_OWN and the shared objects at AT_SHARED.
 * Each vat is collected first, which lays its objects out in an order that
 * depends only on what refers to what. So one state of an environment has one
 * file, byte for byte, and two files can be compared to see whether two
 * runs came to the same place.
 *
 * The shared objects are not in the file. They come from the program that
 * loads it, which must be the one that saved it: the file carries the
 * stamp a boot image carries.
 *
 * Not saved: anything of the host's. Ports are objects in the environment and
 * keep their numbers; the host finds them again by name (skep_port_find).
 * A vat that was waiting for a port is still waiting, and is answered
 * again.
 */
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SNAP_MAGIC 0x3130474d49504b53u /* "SKPIMG01", read as bytes */
/* Raise this when the file is laid out differently or vat_record changes:
 * the stamp below sees the kernel and the primitives, not this file. */
#define SNAP_FORMAT 13
#define AT_SHARED ((uint64_t)1 << 32)  /* as in a boot image */
#define AT_OWN ((uint64_t)1 << 40)

/* One description of a vat's record serves both directions. */
typedef struct IO {
    int reading, bad;
    uint8_t *out; /* writing: the bytes so far */
    size_t n, cap;
    const uint8_t *in; /* reading */
    size_t pos, len;
    /* Pointers on their way through: where the two kinds lead on the
     * side they come from, and where on the side they go to. */
    uint64_t own_from, shared_from;
    uint64_t own_len, shared_len;
    uint64_t own_to, shared_to;
} IO;

static void xfer(IO *io, void *p, size_t n)
{
    if (io->reading) {
        if (io->bad || n > io->len - io->pos) {
            io->bad = 1;
            memset(p, 0, n);
            return;
        }
        memcpy(p, io->in + io->pos, n);
        io->pos += n;
        return;
    }
    if (io->n + n > io->cap) {
        size_t cap = io->cap ? io->cap * 2 : 1 << 16;
        while (cap < io->n + n)
            cap *= 2;
        io->out = realloc(io->out, cap);
        if (!io->out)
            vat_fatal("out of memory");
        io->cap = cap;
    }
    memcpy(io->out + io->n, p, n);
    io->n += n;
}

static void xfer64(IO *io, uint64_t *x) { xfer(io, x, sizeof *x); }

/* Where a pointer leads on the other side. Anything that is not a pointer
 * is itself. A pointer that leads nowhere we know spoils the environment. */
static Value moved(IO *io, Value x)
{
    if (!IS_PTR(x) || x == 0)
        return x;
    if ((uint64_t)x - io->own_from < io->own_len)
        return (Value)((uint64_t)x - io->own_from + io->own_to);
    if ((uint64_t)x - io->shared_from < io->shared_len)
        return (Value)((uint64_t)x - io->shared_from + io->shared_to);
    io->bad = 1;
    return V_NIL;
}

/* The same for every pointer in a run of objects, where it stands. */
static int move_objects(IO *io, uint8_t *mem, size_t len)
{
    for (size_t at = 0; at < len;) {
        Obj *o = (Obj *)(mem + at);
        size_t n = obj_size(o);
        int type = obj_type(o);
        if (n >= (len - at) / 8)
            return 0; /* an object that runs past the end */
        if (type != T_STRING && type != T_SYMBOL && type != T_BYTES &&
            type != T_FLOAT)
            for (size_t i = 0; i < n; i++)
                o->f[i] = moved(io, o->f[i]);
        at += 8 * (1 + n);
    }
    return !io->bad;
}

/* A number of the record: any integer field. */
#define NUMBER(field)                                                         \
    do {                                                                      \
        uint64_t x_ = (uint64_t)(field);                                      \
        xfer64(io, &x_);                                                      \
        if (io->reading)                                                      \
            (field) = x_;                                                     \
    } while (0)

/* A value of the record: it may point into the vat's memory. */
#define VALUE(field)                                                          \
    do {                                                                      \
        uint64_t x_ = io->reading ? 0 : (uint64_t)moved(io, (field));         \
        xfer64(io, &x_);                                                      \
        if (io->reading)                                                      \
            (field) = moved(io, (Value)x_);                                   \
    } while (0)

/* What makes every part of the file start on a whole word. */
static void pad(IO *io, size_t len)
{
    uint8_t zero[8] = {0};
    if (len & 7)
        xfer(io, zero, 8 - (len & 7));
}

/* Everything of a vat's record that outlasts a call of skep_env_run.
 * What is left out is used only inside one (the root stack, the notes an
 * error leaves for the code that keeps its turn, the collector's own), or
 * counts what this process did and not what the environment is: how often the
 * collector ran and how often a turn was cut for fuel. */
static void vat_record(IO *io, Vat *v)
{
    NUMBER(v->ended);
    NUMBER(v->epoch);
    NUMBER(v->waiting);
    NUMBER(v->wait_port);
    NUMBER(v->pending_error);
    if (v->pending_error) {
        /* An error the host answered a port with, not yet raised: its
         * words are still in the record and not in an object. */
        xfer(io, v->err, sizeof v->err);
        xfer(io, v->err_plain, sizeof v->err_plain);
    }
    NUMBER(v->stopped);
    NUMBER(v->may_own);
    NUMBER(v->ends_seen);
    NUMBER(v->nexports);
    NUMBER(v->pending_free);
    NUMBER(v->turn_queued);
    NUMBER(v->turn_reply_vat);
    NUMBER(v->turn_reply_id);
    NUMBER(v->starter);
    NUMBER(v->turn_limit);
    NUMBER(v->turn_used);
    NUMBER(v->memory_limit);
    NUMBER(v->memory_checked);
    NUMBER(v->memory_due);
    NUMBER(v->sup_vat);
    NUMBER(v->sup_id);
    NUMBER(v->halts);
    NUMBER(v->spared);
    NUMBER(v->halt_kind);
    NUMBER(v->stepping);
    NUMBER(v->step_armed);
    NUMBER(v->step_depth);
    NUMBER(v->send_count);
    NUMBER(v->ic_hits);
    NUMBER(v->instr_count);
    NUMBER(v->alloc_bytes);
    NUMBER(v->turn_count);

    VALUE(v->ctx);
    VALUE(v->result);
    VALUE(v->lobby);
    VALUE(v->wait_request);
    VALUE(v->wait_name);
    VALUE(v->held);
    VALUE(v->q_head);
    VALUE(v->q_tail);
    VALUE(v->method_caches);
    VALUE(v->exports);
    VALUE(v->export_refs);
    VALUE(v->pending);
    VALUE(v->turn_promise);
    VALUE(v->turn_what);
    VALUE(v->halted);
    VALUE(v->turn_extra);
    VALUE(v->attempt);
    for (int i = 0; i < WK_COUNT; i++)
        VALUE(v->wk[i]);
}

static uint64_t count_messages(const Vat *v)
{
    uint64_t n = 0;
    for (const Msg *m = v->in_head; m; m = m->next)
        n++;
    return n;
}

static uint64_t count_notes(const Vat *v)
{
    uint64_t n = 0;
    for (const RefNote *r = v->refs_head; r; r = r->next)
        n++;
    return n;
}

/* A vat's memory, its symbols and its record: all of it but what is
 * waiting for it or on its way out. */
static int save_memory(IO *io, Vat *v)
{
    uint64_t owning = v->shared_len == 0;
    uint64_t len = v->ended ? 0 : (uint64_t)(v->top - v->space);
    uint64_t symcap = v->symcap, symcount = v->symcount;
    xfer64(io, &owning);
    xfer64(io, &len);
    xfer64(io, &symcap);
    xfer64(io, &symcount);
    io->own_from = (uint64_t)(uintptr_t)v->space;
    io->own_len = len;
    /* The memory is copied as it is, and the copy is what is changed. */
    size_t at = io->n;
    if (len)
        xfer(io, v->space, (size_t)len);
    if (!move_objects(io, io->out + at, (size_t)len))
        return 0;
    for (size_t i = 0; i < v->symcap; i++)
        VALUE(v->symtab[i]);
    vat_record(io, v);
    return !io->bad;
}

static void save_message(IO *io, Msg *m, int with_to)
{
    uint64_t head[6] = {(uint64_t)m->kind,   (uint64_t)m->from,
                        (uint64_t)m->target, (uint64_t)m->reply,
                        m->memo,             m->len};
    xfer(io, head, sizeof head);
    if (with_to) {
        uint64_t to = (uint64_t)m->to;
        xfer64(io, &to);
    }
    if (m->len)
        xfer(io, m->data, m->len);
    pad(io, m->len);
}

static int save_vat(IO *io, Vat *v)
{
    if (!save_memory(io, v))
        return 0;
    uint64_t n = count_messages(v);
    xfer64(io, &n);
    for (Msg *m = v->in_head; m; m = m->next)
        save_message(io, m, 0);
    n = count_notes(v);
    xfer64(io, &n);
    for (RefNote *r = v->refs_head; r; r = r->next) {
        uint64_t note[2] = {(uint64_t)r->id, (uint64_t)r->delta};
        xfer(io, note, sizeof note);
    }
    /* What it has sent inside an attempt that is still open. */
    n = (uint64_t)v->held_count;
    xfer64(io, &n);
    for (Msg *m = v->held_head; m; m = m->next)
        save_message(io, m, 1);
    n = (uint64_t)v->heldref_count;
    xfer64(io, &n);
    for (RefNote *r = v->heldref_head; r; r = r->next) {
        uint64_t note[3] = {(uint64_t)r->vat, (uint64_t)r->id,
                            (uint64_t)r->delta};
        xfer(io, note, sizeof note);
    }
    return !io->bad;
}

/*
 * A vat's memory copied into a vat that has none: what save_vat and
 * load_vat do between them, with no file between. The memory is taken as
 * it lies, what nothing refers to included, since the vat copied may not
 * be anyone's to collect; the caller collects the copy. Of the record,
 * what says which objects the vat has and what it is allowed goes over:
 * nothing of what it was doing, of who waits for it or of what it waits
 * for. `*at` is a value of `from` on the way in and the same value in
 * `to` on the way out. 0 if a pointer led nowhere.
 */
int snap_copy_vat(Vat *from, Vat *to, Value *at)
{
    IO io;
    memset(&io, 0, sizeof io);
    size_t len = (size_t)(from->top - from->space);
    size_t size = from->space_size > len ? from->space_size : len;
    to->space = malloc(size ? size : 8);
    to->symtab = malloc(from->symcap ? from->symcap * sizeof(Value) : 1);
    if (!to->space || !to->symtab)
        vat_fatal("out of memory");
    memcpy(to->space, from->space, len);
    to->top = to->space + len;
    to->limit = to->space + size;
    to->space_size = size;
    to->live_after_gc = len;
    io.own_from = (uint64_t)(uintptr_t)from->space;
    io.own_len = len;
    io.own_to = (uint64_t)(uintptr_t)to->space;
    io.shared_from = io.shared_to = (uint64_t)from->shared_lo;
    io.shared_len = from->shared_len;
    if (!move_objects(&io, to->space, len))
        return 0;
    to->symcap = from->symcap;
    to->symcount = from->symcount;
    for (size_t i = 0; i < from->symcap; i++)
        to->symtab[i] = moved(&io, from->symtab[i]);
    to->shared_lo = from->shared_lo;
    to->shared_len = from->shared_len;
    to->may_own = from->may_own;
    to->epoch = from->epoch;
    to->lobby = moved(&io, from->lobby);
    for (int i = 0; i < WK_COUNT; i++)
        to->wk[i] = moved(&io, from->wk[i]);
    to->method_caches = moved(&io, from->method_caches);
    to->turn_limit = from->turn_limit;
    to->memory_limit = from->memory_limit;
    to->memory_due = 0;
    *at = moved(&io, *at);
    return !io.bad;
}

/*
 * A vat as it stands, as bytes that mean the same wherever they come to
 * lie: its memory, its symbols and its record, as an environment has them,
 * with every pointer a number counted from where the vat's memory or the
 * shared objects begin. An attempt keeps them, in an object of the vat's
 * own, for the way back (environment.c). The caller frees them.
 */
static int load_memory(IO *io, Vat *v);

char *snap_checkpoint(Vat *v, size_t *n)
{
    IO io;
    memset(&io, 0, sizeof io);
    if (v->shared_len) {
        io.shared_from = (uint64_t)v->shared_lo;
        io.shared_len = v->shared_len;
    }
    io.shared_to = AT_SHARED;
    io.own_to = AT_OWN;
    if (!save_memory(&io, v))
        vat_fatal("a vat's memory points outside the vat");
    *n = io.n;
    return (char *)io.out;
}

/*
 * The vat as it was when those bytes were taken. Its memory is replaced,
 * and of its record what says which objects it has and where the turn
 * stood: not what it has been told since or has used (its limits, the
 * fuel the turn has spent, whether it is stopped, who supervises it, its
 * counts). 0 if the bytes are not what snap_checkpoint wrote.
 */
int snap_restore(Vat *v, const char *bytes, size_t n)
{
    IO io;
    memset(&io, 0, sizeof io);
    io.reading = 1;
    io.in = (const uint8_t *)bytes;
    io.len = n;
    io.own_from = AT_OWN;
    io.shared_from = AT_SHARED;
    const Template *k = v->env->kernel;
    io.shared_len = k->len;
    io.shared_to = (uint64_t)(uintptr_t)k->bytes;
    Vat was = *v;
    was.space = NULL; /* load_memory frees what it replaces: not these */
    was.symtab = NULL;
    was.shared_lo = (uintptr_t)k->bytes;
    was.shared_len = k->len;
    if (!load_memory(&io, &was)) {
        free(was.space);
        free(was.symtab);
        return 0;
    }
    free(v->space);
    free(v->symtab);
    v->space = was.space;
    assigns_forget(v);
    v->top = was.top;
    v->limit = was.limit;
    v->space_size = was.space_size;
    v->live_after_gc = was.live_after_gc;
    v->symtab = was.symtab;
    v->symcap = was.symcap;
    v->symcount = was.symcount;
    v->shared_lo = was.shared_lo;
    v->shared_len = was.shared_len;
    v->epoch = was.epoch;
    v->waiting = was.waiting;
    v->wait_port = was.wait_port;
    v->ends_seen = was.ends_seen;
    v->nexports = was.nexports;
    v->pending_free = was.pending_free;
    v->turn_queued = was.turn_queued;
    v->turn_reply_vat = was.turn_reply_vat;
    v->turn_reply_id = was.turn_reply_id;
    v->ctx = was.ctx;
    v->result = was.result;
    v->lobby = was.lobby;
    v->wait_request = was.wait_request;
    v->wait_name = was.wait_name;
    v->held = was.held;
    v->q_head = was.q_head;
    v->q_tail = was.q_tail;
    v->method_caches = was.method_caches;
    v->exports = was.exports;
    v->export_refs = was.export_refs;
    v->pending = was.pending;
    v->turn_promise = was.turn_promise;
    v->turn_what = was.turn_what;
    v->halted = was.halted;
    v->turn_extra = was.turn_extra;
    v->attempt = was.attempt;
    for (int i = 0; i < WK_COUNT; i++)
        v->wk[i] = was.wk[i];
    v->nstack = 0;
    v->pending_error = 0;
    fars_rebuild(v);
    return 1;
}

/* The built-in objects as a number that is the same wherever they lie:
 * that of the boot image they would make. Two programs whose numbers agree
 * hold the same objects at the same distances from each other, and write
 * this file the same way. */
static uint64_t shared_sum(const Env *env)
{
    void *bytes;
    size_t n = template_save(env->kernel, 0, &bytes);
    uint64_t h = 1469598103934665603u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ ((const uint8_t *)bytes)[i]) * 1099511628211u;
    free(bytes);
    return (h ^ SNAP_FORMAT) * 1099511628211u;
}

#define HEAD 10 /* words at the start of the file */

/* A number for the state a saved image holds. The host's tag is not part
 * of the state. */
uint64_t snap_sum(const void *bytes, size_t len)
{
    uint64_t h = 1469598103934665603u;
    for (size_t i = 0; i < len; i++)
        if (i < 16 || i >= 24)
            h = (h ^ ((const uint8_t *)bytes)[i]) * 1099511628211u;
    return h;
}

size_t skep_env_save(SkepEnv *env, uint64_t tag, void **bytes)
{
    size_t n = snap_write(env, tag, bytes);
    if (n)
        journal_note(env, J_CHECK, 0, journal_settings(env),
                     snap_sum(*bytes, n), NULL, 0);
    return n;
}

size_t snap_write(Env *env, uint64_t tag, void **bytes)
{
    *bytes = NULL;
    /* Each vat's memory is first brought down to what is alive, in a
     * space of the size that follows from it. That can tell another vat
     * that references to it are gone, so all of it is done before any of
     * them is written. */
    for (int i = 0; i < env->nvats; i++) {
        Vat *v = env->vats[i];
        if (v->ended)
            continue;
        if (v->nstack || v->in_gc)
            return 0; /* inside skep_env_run: there is no saving here */
    }
    for (int i = 0; i < env->nvats; i++)
        if (!env->vats[i]->ended)
            vat_settle(env->vats[i]);
    IO io;
    memset(&io, 0, sizeof io);
    io.shared_from = (uint64_t)(uintptr_t)env->kernel->bytes;
    io.shared_len = env->kernel->len;
    io.shared_to = AT_SHARED;
    io.own_to = AT_OWN;
    uint64_t head[HEAD] = {SNAP_MAGIC,
                           boot_stamp() ^ shared_sum(env),
                           tag,
                           env->kernel->len,
                           (uint64_t)env->nvats,
                           (uint64_t)env->current,
                           (uint64_t)env->last,
                           (uint64_t)env->nports,
                           env->messages,
                           env->ends};
    xfer(&io, head, sizeof head);
    for (int i = 0; i < env->nvats; i++)
        if (!save_vat(&io, env->vats[i])) {
            /* A pointer that leads out of its vat: invariant 9 is broken,
             * and what would be written could not be read. */
            free(io.out);
            return 0;
        }
    *bytes = io.out;
    return io.n;
}

/* A vat that had ended when the environment was saved: what vat_finalize
   leaves. */
static void make_ended(Vat *v)
{
    free(v->space);
    free(v->symtab);
    v->space = v->top = v->limit = NULL;
    v->space_size = v->live_after_gc = 0;
    v->symtab = NULL;
    v->symcap = v->symcount = 0;
}

static int load_memory(IO *io, Vat *v)
{
    uint64_t owning, len, symcap, symcount;
    xfer64(io, &owning);
    xfer64(io, &len);
    xfer64(io, &symcap);
    xfer64(io, &symcount);
    if (io->bad || (len & 7) || len > io->len - io->pos ||
        symcap > (io->len - io->pos - len) / sizeof(Value))
        return 0;

    /* The memory, of the size a vat that was just saved has. */
    size_t size = vat_settled_size((size_t)len);
    free(v->space);
    v->space = malloc(size);
    free(v->symtab);
    v->symtab = malloc(symcap ? (size_t)symcap * sizeof(Value) : 1);
    if (!v->space || !v->symtab)
        vat_fatal("out of memory");
    v->top = v->space + len;
    v->limit = v->space + size;
    v->space_size = size;
    v->live_after_gc = (size_t)len;
    v->symcap = (size_t)symcap;
    v->symcount = (size_t)symcount;
    io->own_len = len;
    io->own_to = (uint64_t)(uintptr_t)v->space;
    if (owning) {
        v->shared_lo = 0;
        v->shared_len = 0;
    }
    xfer(io, v->space, (size_t)len);
    if (io->bad || !move_objects(io, v->space, (size_t)len))
        return 0;
    for (size_t i = 0; i < v->symcap; i++)
        VALUE(v->symtab[i]);
    vat_record(io, v);
    return !io->bad;
}

static Msg *load_message(IO *io, int with_to)
{
    uint64_t head[6], to = 0;
    xfer(io, head, sizeof head);
    if (with_to)
        xfer64(io, &to);
    if (io->bad || head[5] > io->len - io->pos) {
        io->bad = 1;
        return NULL;
    }
    Msg *m = malloc(sizeof *m + (size_t)head[5]);
    if (!m)
        vat_fatal("out of memory");
    m->next = NULL;
    m->kind = (int)head[0];
    m->from = (int)head[1];
    m->target = (int64_t)head[2];
    m->reply = (int64_t)head[3];
    m->memo = (uint32_t)head[4];
    m->len = (size_t)head[5];
    m->to = (int)to;
    xfer(io, m->data, m->len);
    pad(io, m->len);
    return m;
}

static int load_vat(IO *io, Vat *v)
{
    if (!load_memory(io, v))
        return 0;
    uint64_t n;
    xfer64(io, &n);
    for (uint64_t k = 0; k < n && !io->bad; k++) {
        Msg *m = load_message(io, 0);
        if (!m)
            return 0;
        if (v->in_tail)
            v->in_tail->next = m;
        else
            v->in_head = m;
        v->in_tail = m;
    }
    xfer64(io, &n);
    for (uint64_t k = 0; k < n && !io->bad; k++) {
        uint64_t note[2];
        xfer(io, note, sizeof note);
        RefNote *r = malloc(sizeof *r);
        if (!r)
            vat_fatal("out of memory");
        r->next = NULL;
        r->id = (int64_t)note[0];
        r->delta = (int64_t)note[1];
        if (v->refs_tail)
            v->refs_tail->next = r;
        else
            v->refs_head = r;
        v->refs_tail = r;
    }
    xfer64(io, &n);
    for (uint64_t k = 0; k < n && !io->bad; k++) {
        Msg *m = load_message(io, 1);
        if (!m)
            return 0;
        if (v->held_tail)
            v->held_tail->next = m;
        else
            v->held_head = m;
        v->held_tail = m;
        v->held_count++;
    }
    xfer64(io, &n);
    for (uint64_t k = 0; k < n && !io->bad; k++) {
        uint64_t note[3];
        xfer(io, note, sizeof note);
        RefNote *r = malloc(sizeof *r);
        if (!r)
            vat_fatal("out of memory");
        r->next = NULL;
        r->vat = (int)note[0];
        r->id = (int64_t)note[1];
        r->delta = (int64_t)note[2];
        if (v->heldref_tail)
            v->heldref_tail->next = r;
        else
            v->heldref_head = r;
        v->heldref_tail = r;
        v->heldref_count++;
    }
    if (io->bad)
        return 0;
    if (v->ended)
        make_ended(v);
    else
        fars_rebuild(v);
    return 1;
}

int skep_env_restore(SkepEnv *env, const void *bytes, size_t len,
                       uint64_t *tag, char *err, size_t errlen)
{
    IO io;
    memset(&io, 0, sizeof io);
    io.reading = 1;
    io.in = bytes;
    io.len = len;
    uint64_t head[HEAD];
    xfer(&io, head, sizeof head);
    if (io.bad || head[0] != SNAP_MAGIC) {
        snprintf(err, errlen, "that is not a saved image");
        return 0;
    }
    if (head[3] != env->kernel->len ||
        head[1] != (boot_stamp() ^ shared_sum(env))) {
        snprintf(err, errlen, "the image was saved by another version of "
                              "this program");
        return 0;
    }
    if (head[4] == 0 || head[4] > 1u << 24) {
        snprintf(err, errlen, "the saved image is damaged");
        return 0;
    }
    io.own_from = AT_OWN;
    io.shared_from = AT_SHARED;
    io.shared_len = head[3];
    io.shared_to = (uint64_t)(uintptr_t)env->kernel->bytes;

    /* From here the environment holds the saved vats or nothing that can run.
       */
    for (int i = 0; i < env->nvats; i++)
        vat_destroy(env->vats[i]);
    env->nvats = 0;
    env->journaling = 0; /* a journal goes on from one state, not across */
    for (uint64_t i = 0; i < head[4]; i++) {
        Vat *v = vat_create(env, NULL, env->cfg.heap_bytes, 0, err, errlen);
        if (!v)
            return 0;
        if (!load_vat(&io, v)) {
            snprintf(err, errlen, "the saved image is damaged");
            return 0;
        }
    }
    if (tag)
        *tag = head[2];
    env->current = (int)head[5];
    env->last = (int)head[6];
    env->nports = (int64_t)head[7];
    env->messages = head[8];
    env->ends = head[9];
    return 1;
}

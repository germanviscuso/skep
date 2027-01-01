/*
 * vat.c - creating a vat, bootstrapping its first objects, and the public API.
 *
 * A vat is one agent's world: a heap, a root object (the lobby) and at most
 * one thread of control. An environment holds many (environment.c), and they
 * share nothing: each one compiles its own copy of the kernel.
 */
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_HEAP (1u << 20)
#define MIN_HEAP (64u << 10)

static Value new_slot_object(Vat *v, size_t capacity)
{
    Obj *o = vat_alloc_values(v, T_SLOTS, 1 + capacity);
    o->f[0] = v->wk[WK_EMPTY_MAP];
    return VAL(o);
}

/*
 * Build the handful of objects that must exist before any Skep code can run:
 * an empty object for each built-in kind of value, the `traits` object that
 * names them, and the lobby. Everything else is defined by the kernel.
 */
static void bootstrap(Vat *v)
{
    static const struct {
        const char *name;
        int wk;
    } kinds[] = {
        {"object", WK_OBJECT},   {"number", WK_NUMBER}, {"integer", WK_INTEGER},
        {"float", WK_FLOAT},     {"string", WK_STRING}, {"symbol", WK_SYMBOL},
        {"array", WK_ARRAY},     {"block", WK_BLOCK},   {"nil", WK_NIL},
        {"boolean", WK_BOOLEAN}, {"true", WK_TRUE},     {"false", WK_FALSE},
        {"port", WK_PORT},       {"error", WK_ERROR},   {"far", WK_FAR},
        {"promise", WK_PROMISE}, {"vat", WK_VAT},
        {"environment", WK_ENVIRONMENT},
        {"context", WK_CONTEXT}, {"halt", WK_HALT},
        {"largeInteger", WK_LARGE}, {"bytes", WK_BYTES},
    };
    size_t nkinds = sizeof kinds / sizeof kinds[0];

    Obj *em = vat_alloc_values(v, T_MAP, 1);
    em->f[0] = MK_INT(0);
    v->wk[WK_EMPTY_MAP] = VAL(em);

    for (size_t i = 0; i < nkinds; i++)
        v->wk[kinds[i].wk] = new_slot_object(v, 8);
    v->wk[WK_TRAITS] = new_slot_object(v, 32);
    v->lobby = new_slot_object(v, 32);

    for (size_t i = 0; i < nkinds; i++) {
        Value name = sym_intern(v, kinds[i].name, strlen(kinds[i].name));
        v->wk[WK_TRAITS] =
            obj_set_slot(v, v->wk[WK_TRAITS], name, 0, v->wk[kinds[i].wk]);
    }
    Value name = sym_intern(v, "traits", 6);
    v->lobby = obj_set_slot(v, v->lobby, name, 0, v->wk[WK_TRAITS]);
    name = sym_intern(v, "lobby", 5);
    v->lobby = obj_set_slot(v, v->lobby, name, 0, v->lobby);
    /* What onError: hands its handler. The shape is made once, so that
     * catching an error allocates one object and changes no maps. */
    static const struct {
        const char *name;
        int flags;
    } eslots[] = {{"parent", SLOT_PARENT}, {"message", 0}, {"wholeTrace", 0},
                  {"summary", 0}, {"kind", 0}};
    v->wk[WK_ERROR_PROTO] = new_slot_object(v, 5);
    for (size_t i = 0; i < 5; i++) {
        name = sym_intern(v, eslots[i].name, strlen(eslots[i].name));
        v->wk[WK_ERROR_PROTO] =
            obj_set_slot(v, v->wk[WK_ERROR_PROTO], name, eslots[i].flags,
                         i == 0 ? v->wk[WK_ERROR] : V_NIL);
    }
    v->wk[WK_SYM_PRINTSTRING] = sym_intern(v, "printString", 11);
    v->wk[WK_SYM_NOT_UNDERSTOOD] = sym_intern(v, "notUnderstood:with:", 19);
    v->wk[WK_SYM_UNWRITTEN] = sym_intern(v, "unwritten:with:", 15);
    v->wk[WK_SYM_FAILED] = sym_intern(v, "failed:in:", 10);
    v->wk[WK_SYM_ENDED] = sym_intern(v, "ended:", 6);
    v->wk[WK_SYM_PROVISIONAL] = sym_intern(v, "provisional", 11);
    v->wk[WK_SYM_PROVISIONAL_FAILED] =
        sym_intern(v, "provisional:failedWith:because:", 31);
}

/* The table of vats is the environment's. With several threads a new vat goes
 * into it held by whoever is making it, who lets it go when it is whole
 * (vat_start_prim). */
static Vat *vat_register(Env *env, Vat *v, Vat *by)
{
    if (by)
        vat_turn(by); /* the order vats are made in gives them numbers */
    if (env->nvats == env->cap) {
        int cap = env->cap ? env->cap * 2 : 8;
        Vat **vats = realloc(env->vats, (size_t)cap * sizeof *vats);
        if (!vats) {
            if (by)
                vat_unlock(by);
            vat_destroy(v);
            return NULL;
        }
        env->vats = vats;
        env->cap = cap;
    }
    v->id = env->nvats;
    v->starter = by ? by->id : -1;
    v->ends_seen = env->ends;
    v->taken = env->threaded;
    env->vats[env->nvats++] = v;
    if (by)
        vat_unlock(by);
    return v;
}

/*
 * The first vat of an environment builds its world from nothing: the bootstrap
 * objects, then the kernel, compiled and run. A copy of the result is kept,
 * and every later vat starts as that copy (vat_adopt), which takes a memcpy
 * and one pass over the objects.
 */
/*
 * What a boot image has to agree with to be loaded: the kernel's text,
 * the table of primitives, and the numbers that say how objects and code
 * are laid out. BOOT_FORMAT is raised by hand when the VM changes what a
 * compiled kernel means in a way none of those shows.
 */
#define BOOT_FORMAT 6

uint64_t boot_stamp(void)
{
    uint64_t h = 0xcbf29ce484222325u;
    for (size_t i = 0; i < skep_kernel_len; i++)
        h = (h ^ (uint8_t)skep_kernel[i]) * 0x100000001b3u;
    h = prims_stamp(h);
    const uint64_t shape[] = {BOOT_FORMAT, sizeof(Value), sizeof(void *),
                              WK_COUNT, M_SIZE, C_FIXED, IC_WORDS,
                              PR_SIZE, FAR_SIZE, VAT_SIZE,
                              OP_JUMP_IF_FALSE, T_HALT,
                              0x0102030405060708u /* byte order */};
    const uint8_t *b = (const uint8_t *)shape;
    for (size_t i = 0; i < sizeof shape; i++)
        h = (h ^ b[i]) * 0x100000001b3u;
    return h;
}

size_t skep_boot_image(SkepEnv *env, void **bytes)
{
    return template_save(env->kernel, boot_stamp(), bytes);
}

int skep_env_booted(const SkepEnv *env) { return env->booted; }

static void kernel_ready(Env *env)
{
    if (env->cfg.host.seal)
        env->cfg.host.seal(env->cfg.host.ud, env->kernel->bytes,
                           env->kernel->sealed, 1);
}

/* A vat's record as every vat's starts, with no memory yet. */
static Vat *vat_blank(Env *env)
{
    Vat *v = calloc(1, sizeof *v);
    if (!v)
        return NULL;
    v->env = env;
    v->gc_stress = env->cfg.gc_stress != 0;
    v->host = env->cfg.host;
    v->ctx = v->result = v->lobby = v->prim_method = V_NIL;
    v->wait_request = v->held = v->q_head = v->q_tail = V_NIL;
    v->exports = v->export_refs = v->pending = v->turn_promise = V_NIL;
    v->method_caches = V_NIL;
    v->turn_what = v->wait_name = V_NIL;
    v->halted = v->turn_extra = v->attempt = V_NIL;
    v->pending_free = v->turn_reply_id = -1;
    v->turn_reply_vat = v->sup_vat = -1;
    for (int i = 0; i < WK_COUNT; i++)
        v->wk[i] = V_NIL;
    return v;
}

/*
 * A vat in the environment's table that has a record and no memory: one that
 * is to be the copy of another, which whoever asked for it fills in
 * (vat_fork_prim).
 */
Vat *vat_create_empty(Env *env, Vat *by)
{
    Vat *v = vat_blank(env);
    return v ? vat_register(env, v, by) : NULL;
}

Vat *vat_create(Env *env, Vat *by, size_t heap_bytes, int owning, char *err,
                size_t errlen)
{
    Vat *v = vat_blank(env);
    if (!v)
        return NULL;
    /* The first vat of an environment that was given a boot image starts from
     * it, as every later vat starts from the copy the first one leaves. */
    if (!env->kernel && env->cfg.boot) {
        env->kernel =
            template_load(env->cfg.boot, env->cfg.boot_len, boot_stamp());
        if (env->kernel) {
            env->booted = 1;
            kernel_ready(env);
        }
    }
    size_t size = heap_bytes ? heap_bytes : DEFAULT_HEAP;
    if (size < MIN_HEAP)
        size = MIN_HEAP;
    size = (size + 7) & ~(size_t)7;
    v->space = malloc(size);
    if (!v->space) {
        free(v);
        return NULL;
    }
    v->top = v->space;
    v->limit = v->space + size;
    v->space_size = size;

    /* Every vat starts on the shared copy. One that may change the
     * built-in objects takes its own when it first does (vat_frozen). */
    v->may_own = owning != 0;
    if (env->kernel) {
        vat_share(v, env->kernel);
        return vat_register(env, v, by);
    }

    /* (SkepConfig.gc_stress says whether making the built-in objects
     * is collected at every allocation too.) */
    v->gc_stress = env->cfg.gc_stress > 1;
    bootstrap(v);

    int ok = 1;
    if (!env->cfg.kernel) {
        vat_error(v, "there is no kernel to start from: neither a boot "
                     "image this VM can use nor a compiled kernel");
        ok = 0;
    }
    ok = ok && kernel_load(v, env->cfg.kernel, env->cfg.kernel_len);
    v->gc_stress = env->cfg.gc_stress != 0;
    /* Every message a vat is sent starts in this method. */
    Lookup lk;
    if (ok && (!vat_lookup(v, v->wk[WK_VAT],
                           sym_intern(v, "deliver:to:with:", 16), &lk) ||
               !is_type(lk.value, T_METHOD))) {
        vat_error(v, "traits vat does not define deliver:to:with:");
        ok = 0;
    }
    if (ok)
        v->wk[WK_TURN] = lk.value;
    /* (A kernel that was compiled before there was one refuses nothing.) */
    if (ok && vat_lookup(v, v->wk[WK_VAT],
                         sym_intern(v, "arrived:to:with:", 16), &lk) &&
        is_type(lk.value, T_METHOD))
        v->wk[WK_ARRIVED] = lk.value;
    /* What a halted turn goes on from when a context is to answer a
     * value: a method that answers its argument (debug.c). */
    if (ok && (!vat_lookup(v, v->wk[WK_HALT], sym_intern(v, "answer:", 7),
                           &lk) ||
               !is_type(lk.value, T_METHOD))) {
        vat_error(v, "traits halt does not define answer:");
        ok = 0;
    }
    if (ok)
        v->wk[WK_ANSWER] = lk.value;
    if (!ok) {
        if (err)
            snprintf(err, errlen, "kernel: %s\n%s", v->err, v->trace);
        vat_destroy(v);
        return NULL;
    }
    v->result = V_NIL;
    /* A copy of what the first vat built is what every vat shares, and
     * nothing changes it. The first vat lets go of the original and
     * shares the copy like any other, so that it is the same vat whether
     * the kernel was compiled here or came from a boot image. */
    env->kernel = vat_capture(v);
    template_settle(env->kernel);
    kernel_ready(env);
    free(v->symtab);
    v->symtab = NULL;
    v->top = v->space;
    v->live_after_gc = 0;
    v->ctx = v->result = v->lobby = v->prim_method = V_NIL;
    v->method_caches = V_NIL;
    v->nstack = 0;
    vat_share(v, env->kernel);
    return vat_register(env, v, by);
}

void vat_destroy(Vat *v)
{
    if (!v)
        return;
    attempt_forget(v);
    while (v->in_head) {
        Msg *m = v->in_head;
        v->in_head = m->next;
        free(m);
    }
    while (v->refs_head) {
        RefNote *n = v->refs_head;
        v->refs_head = n->next;
        free(n);
    }
    free(v->fars);
    free(v->space);
    free(v->symtab);
    free(v);
}

static int slot_of(Vat *v, Value of, const char *name, Lookup *lk)
{
    PUSH(of);
    Value sel = sym_intern(v, name, strlen(name));
    int found = vat_lookup(v, ST(0), sel, lk);
    POPN(1);
    return found && lk->kind == LK_READ;
}

/* The message is delivered as one from another vat is, by `traits vat
 * deliver:to:with:`, so it goes through the lookup and the hooks any send
 * does. The turn is the host's own: it answers to nobody. */
int skep_send(SkepVat *v, const char *selector, const char *const *texts,
              size_t n)
{
    Lookup lk;
    v->err[0] = 0;
    v->trace[0] = 0;
    if (!slot_of(v, v->lobby, "traits", &lk) ||
        !slot_of(v, lk.value, "host", &lk)) {
        vat_error(v, "the environment has no `traits host` to speak to");
        return 0;
    }
    PUSH(lk.value);
    if (!slot_of(v, ST(0), selector, &lk)) {
        POPN(1);
        vat_error(v, "the environment does not understand '%s'", selector);
        return 0;
    }
    PUSH(VAL(vat_alloc_values(v, T_ARRAY, n + 1)));
    OBJ(ST(0))->f[0] = v->lobby;
    for (size_t i = 0; i < n; i++) {
        Value s = str_new(v, texts[i], strlen(texts[i]));
        OBJ(ST(0))->f[i + 1] = s;
    }
    PUSH(sym_intern(v, selector, strlen(selector)));
    v->ctx = V_NIL;
    v->turn_used = 0;
    PUSH(v->wk[WK_VAT]);
    PUSH(v->wk[WK_TURN]);
    Obj *c = vat_new_context(v);
    POPN(2);
    if (!c) {
        POPN(3);
        return 0;
    }
    c->f[C_FIXED] = ST(0);
    c->f[C_FIXED + 1] = ST(2);
    c->f[C_FIXED + 2] = ST(1);
    v->ctx = VAL(c);
    POPN(3);
    if (v->env->journaling && !v->env->replaying) {
        /* What was said, each text with a byte 0 after it. */
        size_t len = strlen(selector) + 1;
        for (size_t i = 0; i < n; i++)
            len += strlen(texts[i]) + 1;
        char *said = malloc(len), *at = said;
        if (!said)
            vat_fatal("out of memory");
        for (size_t i = 0; i <= n; i++) {
            const char *t = i ? texts[i - 1] : selector;
            memcpy(at, t, strlen(t) + 1);
            at += strlen(t) + 1;
        }
        journal_note(v->env, J_SEND, v->id, (int64_t)n, 0, said, len);
        free(said);
    }
    return 1;
}

/* ------------------------------------------------------------------- ports */

int skep_port_find(SkepVat *v, const char *name)
{
    Lookup lk;
    Value sym = sym_intern(v, name, strlen(name));
    if (!vat_lookup(v, v->lobby, sym, &lk) || lk.kind != LK_READ)
        return 0;
    Value port = OBJ(lk.holder)->f[1 + lk.index];
    return is_type(port, T_PORT) ? (int)INT_VAL(OBJ(port)->f[PORT_ID]) : 0;
}

int skep_vat_id(const SkepVat *vat) { return vat->id; }

SkepVat *skep_env_vat(SkepEnv *env, int id)
{
    return id >= 0 && id < env->nvats ? env->vats[id] : NULL;
}

int skep_port_add(SkepVat *v, const char *name)
{
    size_t n = strlen(name);
    if (n == 0 || n > 64)
        return -1;
    for (size_t i = 0; i < n; i++) {
        char ch = name[i];
        int letter = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
        if (!letter && !(i > 0 && ch >= '0' && ch <= '9'))
            return -1;
    }
    PUSH(sym_intern(v, name, n));
    Obj *p = vat_alloc_values(v, T_PORT, PORT_SIZE);
    p->f[PORT_NAME] = ST(0);
    p->f[PORT_ID] = MK_INT(++v->env->nports);
    v->lobby = obj_set_slot(v, v->lobby, ST(0), 0, VAL(p));
    POPN(1);
    journal_note(v->env, J_PORT, v->id, v->env->nports, 0, name, n);
    return (int)v->env->nports;
}

int skep_request(SkepVat *v, int *port, const char **text, size_t *len)
{
    if (!v->waiting)
        return 0;
    Obj *s = OBJ(v->wait_request);
    if (port)
        *port = (int)v->wait_port;
    if (text)
        *text = bytes_ptr(s);
    if (len)
        *len = bytes_len(s);
    return 1;
}

/* An answer goes on record before the vat can act on it, with a number
 * for the request it answers, so that a replay notices an answer that is
 * given to another question. */
static void note_answer(Vat *v, int kind, const char *text, size_t len)
{
    if (!v->env->journaling || v->env->replaying)
        return;
    Obj *asked = OBJ(v->wait_request);
    journal_note(v->env, kind, v->id, v->wait_port,
                 journal_sum(bytes_ptr(asked), bytes_len(asked)), text, len);
}

/* The send that asked left nil on the stack where its answer belongs, or
 * false if the answer is wanted as bytes and not as a text. */
void skep_reply(SkepVat *v, const char *text, size_t len)
{
    if (!v->waiting)
        return;
    note_answer(v, J_REPLY, text, len);
    Obj *ctx = OBJ(v->ctx);
    int raw = ctx->f[INT_VAL(ctx->f[C_SP]) - 1] == V_FALSE;
    Value s = raw ? bytes_new(v, text, len) : str_new(v, text, len);
    ctx = OBJ(v->ctx);
    ctx->f[INT_VAL(ctx->f[C_SP]) - 1] = s;
    v->waiting = 0;
    v->wait_request = V_NIL;
}

void skep_reply_error(SkepVat *v, const char *message)
{
    if (!v->waiting)
        return;
    note_answer(v, J_REPLY_ERROR, message, strlen(message));
    vat_error(v, KIND("port") "%.400s", message);
    v->waiting = 0;
    v->wait_request = V_NIL;
    v->pending_error = 1;
}

/*
 * A change to an object every vat shares. In a vat that may have its own
 * built-in objects this is where it takes them: the vat copies what it
 * shares into its own heap (objects move), and the instruction that
 * wanted the change is run again, to find its own copy this time
 * (the interpreter's error exit sees to that). Every caller gives up at
 * once on what it was doing, so none is left holding a value that moved.
 * In any other vat it is an error.
 */
int vat_frozen(Vat *v)
{
    if (v->may_own && v->in_run && v->shared_len) {
        vat_take_copy(v);
        v->own_retry = 1;
        return -1;
    }
    return vat_error(v, KIND("shared") "that object is shared by every vat and cannot be "
                        "changed in this one. A vat started with "
                        "startOwning: has its own");
}

Value method_source(Vat *v, Value method)
{
    Value s = OBJ(method)->f[M_SOURCE];
    if (!IS_INT(s))
        return s;
    size_t off = (size_t)(INT_VAL(s) >> 24), len = (size_t)(INT_VAL(s) & 0xFFFFFF);
    if (off + len > skep_kernel_len)
        return V_NIL;
    return str_new(v, skep_kernel + off, len);
}

const char *skep_error(SkepVat *v) { return v->err; }
const char *skep_trace(SkepVat *v) { return v->trace; }

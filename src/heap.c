/*
 * heap.c - a vat's object memory and its copying collector.
 *
 * Each vat owns one heap. Allocation bumps a pointer. When the heap is full,
 * the collector copies everything reachable from the vat's roots into a fresh
 * space (Cheney's algorithm) and frees the old one. Objects move, so C code
 * must never hold a raw pointer or Value across a call that can allocate;
 * it keeps such values on the vat's root stack instead (PUSH / ST / POPN).
 *
 * The same traversal will later write snapshots: a snapshot is a collection
 * whose destination is a file.
 */
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>

void vat_fatal(const char *msg)
{
    fprintf(stderr, "skep: fatal: %s\n", msg);
    abort();
}

void vat_push(Vat *v, Value x)
{
    if (v->nstack >= ROOT_STACK)
        vat_fatal("root stack overflow");
    v->stack[v->nstack++] = x;
}

static Value forward(Vat *v, Value val)
{
    if (!IS_PTR(val))
        return val;
    Obj *o = OBJ(val);
    while ((o->hdr & 7u) == HDR_BECOME)
        o = (Obj *)(uintptr_t)(o->hdr & ~(uint64_t)7);
    if ((o->hdr & 7u) == 0)
        return (Value)o->hdr;
    /* What the vats share stays where it is. Its headers can be read like
     * any other, so this is asked only of an object about to be copied. */
    Value *gone = NULL;
    if (is_shared(v, VAL(o))) {
        if (!v->own_to)
            return VAL(o);
        /* The vat is taking its own copy. Nothing may be written into
         * the shared object, so where it has gone is noted beside. */
        gone = &v->own_to[((uintptr_t)o - v->shared_lo) / 8];
        if (*gone)
            return *gone;
    }
    size_t bytes = 8 * (1 + obj_size(o));
    Obj *copy = (Obj *)v->to_top;
    memcpy(copy, o, bytes);
    v->to_top += bytes;
    if (gone)
        *gone = VAL(copy);
    else
        o->hdr = (uint64_t)(uintptr_t)copy;
    return VAL(copy);
}

static void collect(Vat *v, size_t newsize)
{
    uint8_t *to = malloc(newsize);
    if (!to)
        vat_fatal("out of memory");
    v->in_gc = 1;
    v->to_top = to;

    v->ctx = forward(v, v->ctx);
    v->result = forward(v, v->result);
    v->prim_method = forward(v, v->prim_method);
    v->lobby = forward(v, v->lobby);
    v->wait_request = forward(v, v->wait_request);
    v->held = forward(v, v->held);
    v->q_head = forward(v, v->q_head);
    v->q_tail = forward(v, v->q_tail);
    v->method_caches = forward(v, v->method_caches);
    v->exports = forward(v, v->exports);
    v->export_refs = forward(v, v->export_refs);
    v->pending = forward(v, v->pending);
    v->turn_promise = forward(v, v->turn_promise);
    v->turn_what = forward(v, v->turn_what);
    v->wait_name = forward(v, v->wait_name);
    v->halted = forward(v, v->halted);
    v->turn_extra = forward(v, v->turn_extra);
    v->attempt = forward(v, v->attempt);
    for (int i = 0; i < WK_COUNT; i++)
        v->wk[i] = forward(v, v->wk[i]);
    for (int i = 0; i < v->nstack; i++)
        v->stack[i] = forward(v, v->stack[i]);
    for (size_t i = 0; i < v->symcap; i++)
        if (v->symtab[i])
            v->symtab[i] = forward(v, v->symtab[i]);

    for (uint8_t *scan = to; scan < v->to_top;) {
        Obj *o = (Obj *)scan;
        size_t n = obj_size(o);
        switch (obj_type(o)) {
        case T_STRING:
        case T_SYMBOL:
        case T_BYTES:
        case T_FLOAT:
            break;
        case T_CONTEXT: {
            /* Words above the stack pointer are dead; clear them so that
             * nothing stale survives into the new space. */
            size_t sp = (size_t)INT_VAL(o->f[C_SP]);
            for (size_t i = 0; i < n; i++)
                o->f[i] = i < sp ? forward(v, o->f[i]) : V_NIL;
            break;
        }
        default:
            for (size_t i = 0; i < n; i++)
                o->f[i] = forward(v, o->f[i]);
        }
        scan += 8 * (1 + n);
    }

    fars_sweep(v);
    free(v->space);
    v->space = to;
    assigns_forget(v);
    v->top = v->to_top;
    v->limit = to + newsize;
    v->space_size = newsize;
    v->live_after_gc = (size_t)(v->top - v->space);
    v->gc_count++;
    v->in_gc = 0;
}

void vat_gc(Vat *v, size_t need)
{
    if (v->in_gc)
        vat_fatal("allocation during collection");
    size_t size = v->space_size;
    if (v->live_after_gc * 2 > size)
        size *= 2;
    collect(v, size);
    while ((size_t)(v->limit - v->top) < need + v->space_size / 4)
        collect(v, v->space_size * 2);
}

/*
 * A vat that may change the built-in objects takes its own copy of them,
 * having shared them until now. It is a collection in which what is
 * shared is copied like anything else: every shared object the vat can
 * reach comes into its heap, and every reference to one follows. From
 * here on nothing of this vat's is shared, and it pays for the copy at
 * each collection, as it did from its start before this was put off.
 *
 * The caches this vat kept for shared methods, in a table of its own, are
 * let go: its methods now hold their caches themselves. A context that is
 * running keeps the caches it has.
 */
void vat_take_copy(Vat *v)
{
    size_t shared = v->shared_len;
    v->own_to = calloc(shared / 8 + 1, sizeof(Value));
    if (!v->own_to)
        vat_fatal("out of memory");
    v->method_caches = V_NIL;
    size_t size = v->space_size;
    while (size < (size_t)(v->top - v->space) + shared)
        size *= 2;
    collect(v, size);
    free(v->own_to);
    v->own_to = NULL;
    v->shared_lo = 0;
    v->shared_len = 0;
    while ((size_t)(v->limit - v->top) < v->space_size / 4)
        collect(v, v->space_size * 2);
}

/*
 * When the collector next runs depends on how large the space is, and
 * that on how the vat has grown. A saved image does not say, and need
 * not: a vat that is saved, or whose state is taken for a journal, is
 * given the size that follows from what is alive in it, and a loaded one
 * gets the same. From there the same allocations collect at the same
 * moments in any process, which is what lets a replayed image come to the
 * same bytes (invariant 5 says only that it runs the same code).
 */
size_t vat_settled_size(size_t live)
{
    size_t size = 1u << 16;
    while (size < 2 * live)
        size *= 2;
    return size;
}

void vat_settle(Vat *v)
{
    vat_gc(v, 0);
    size_t want = vat_settled_size(v->live_after_gc);
    if (want > v->space_size) {
        collect(v, want);
    } else {
        /* The memory may be larger than this. What counts is where the
         * vat thinks its space ends. */
        v->space_size = want;
        v->limit = v->space + want;
    }
}

Obj *vat_alloc(Vat *v, int type, size_t nwords)
{
    size_t bytes = 8 * (1 + nwords);
    if ((v->gc_stress && !v->spared) || (size_t)(v->limit - v->top) < bytes)
        vat_gc(v, bytes);
    Obj *o = (Obj *)v->top;
    v->top += bytes;
    v->alloc_bytes += bytes;
    o->hdr = MK_HDR(type, nwords);
    return o;
}

Obj *vat_alloc_values(Vat *v, int type, size_t nwords)
{
    Obj *o = vat_alloc(v, type, nwords);
    for (size_t i = 0; i < nwords; i++)
        o->f[i] = V_NIL;
    return o;
}

/* ------------------------------------------------------------- templates */

#define SEAL_UNIT 65536

/* Memory for `len` bytes of objects and a symbol table of `symcap`. The
 * objects start on a boundary a host can seal at, with nothing else in
 * those pages. */
static void template_room(Template *t, size_t len, size_t symcap)
{
    t->len = len;
    t->sealed = (len + SEAL_UNIT - 1) & ~(size_t)(SEAL_UNIT - 1);
    t->block = malloc(t->sealed + SEAL_UNIT);
    t->symtab = malloc(symcap * sizeof(Value));
    if (!t->block || !t->symtab)
        vat_fatal("out of memory");
    t->bytes = (uint8_t *)(((uintptr_t)t->block + SEAL_UNIT - 1) &
                           ~(uintptr_t)(SEAL_UNIT - 1));
}

Template *vat_capture(Vat *v)
{
    Template *t = calloc(1, sizeof *t);
    if (!t)
        vat_fatal("out of memory");
    symtab_settle(v);
    vat_gc(v, 0); /* so that the copy holds live objects and nothing else */
    template_room(t, (size_t)(v->top - v->space), v->symcap);
    memcpy(t->bytes, v->space, t->len);
    memcpy(t->symtab, v->symtab, v->symcap * sizeof(Value));
    t->base = (uintptr_t)v->space;
    t->lobby = v->lobby;
    memcpy(t->wk, v->wk, sizeof t->wk);
    t->symcap = v->symcap;
    t->symcount = v->symcount;
    t->epoch = v->epoch;
    return t;
}

void template_free(Template *t)
{
    if (!t)
        return;
    free(t->block);
    free(t->symtab);
    free(t);
}

/*
 * Fill an empty heap from a template. The objects are copied as they are,
 * and every pointer among them is moved by the distance between where the
 * template was and where this heap is. The symbol table is laid out by
 * hash, not by address, so it carries over entry for entry.
 */
void vat_adopt(Vat *v, const Template *t)
{
#define MOVED(x) (IS_PTR(x) ? (Value)((x) + delta) : (x))
    uint64_t delta = (uint64_t)((uintptr_t)v->space - t->base);
    memcpy(v->space, t->bytes, t->len);
    v->top = v->space + t->len;
    for (uint8_t *scan = v->space; scan < v->top;) {
        Obj *o = (Obj *)scan;
        size_t n = obj_size(o);
        int type = obj_type(o);
        if (type != T_STRING && type != T_SYMBOL && type != T_BYTES &&
            type != T_FLOAT)
            for (size_t i = 0; i < n; i++)
                o->f[i] = MOVED(o->f[i]);
        scan += 8 * (1 + n);
    }
    v->lobby = MOVED(t->lobby);
    for (int i = 0; i < WK_COUNT; i++)
        v->wk[i] = MOVED(t->wk[i]);
    v->symtab = malloc(t->symcap * sizeof(Value));
    if (!v->symtab)
        vat_fatal("out of memory");
    for (size_t i = 0; i < t->symcap; i++)
        v->symtab[i] = t->symtab[i] ? MOVED(t->symtab[i]) : 0;
    v->symcap = t->symcap;
    v->symcount = t->symcount;
    v->epoch = t->epoch;
    v->live_after_gc = t->len;
#undef MOVED
}

/*
 * Make the copy refer to itself: the pointers in it, which still say where
 * the objects were in the vat they were copied from, now say where they
 * are in the copy. From then on the copy is a kernel in its own right. A
 * vat that shares it points straight into it (vat_share); a vat that is to
 * have its own copies it again (vat_adopt).
 *
 * A shared method cannot hold the caches of every vat that runs it, so
 * each is given a number, and a vat keeps its caches for it in a table.
 */
/* `to` is where the objects are to believe they are. That is where they
 * lie, except in a copy being written out, which is made to believe it
 * lies at an address that is the same in every build. */
static void template_relocate(Template *t, uintptr_t to, int number)
{
#define MOVED(x) (IS_PTR(x) ? (Value)((x) + delta) : (x))
    uint64_t delta = (uint64_t)(to - t->base);
    for (uint8_t *scan = t->bytes; scan < t->bytes + t->len;) {
        Obj *o = (Obj *)scan;
        size_t n = obj_size(o);
        int type = obj_type(o);
        if (type != T_STRING && type != T_SYMBOL && type != T_BYTES &&
            type != T_FLOAT)
            for (size_t i = 0; i < n; i++)
                o->f[i] = MOVED(o->f[i]);
        if (number && type == T_METHOD && o->f[M_CACHES] != V_NIL) {
            /* Caches a method already has are this vat's, not the copy's. */
            int64_t sites = IS_INT(o->f[M_CACHES])
                                ? INT_VAL(o->f[M_CACHES])
                                : (int64_t)(obj_size(OBJ(o->f[M_CACHES])) /
                                            IC_WORDS);
            o->f[M_CACHES] = SHARED_CACHES(++t->nmethods, sites);
        }
        scan += 8 * (1 + n);
    }
    t->lobby = MOVED(t->lobby);
    for (int i = 0; i < WK_COUNT; i++)
        t->wk[i] = MOVED(t->wk[i]);
    for (size_t i = 0; i < t->symcap; i++)
        t->symtab[i] = t->symtab[i] ? MOVED(t->symtab[i]) : 0;
    t->base = to;
#undef MOVED
}

void template_settle(Template *t)
{
    template_relocate(t, (uintptr_t)t->bytes, 1);
}

/*
 * A boot image is a settled copy written out: a header, the objects, the
 * symbol table. The pointers in it say where the objects were when it was
 * written, and loading it moves them to where they are now, which is the
 * pass that settles a copy and nothing more. It is good only for the VM
 * that wrote it: `stamp` stands for the kernel's text, the primitives
 * and the layouts, and an image with another stamp is not loaded.
 */
typedef struct BootHeader {
    uint64_t magic, stamp, base, len, lobby, symcap, symcount, nmethods;
    int64_t epoch;
    uint64_t wk[WK_COUNT];
} BootHeader;

#define BOOT_MAGIC 0x31544f4f42504b53u /* "SKPBOOT1", read as bytes */
#define BOOT_BASE ((uintptr_t)1 << 32)  /* where a written image says it is */

size_t template_save(const Template *t, uint64_t stamp, void **out)
{
    size_t symbytes = t->symcap * sizeof(Value);
    size_t n = sizeof(BootHeader) + t->len + symbytes;
    uint8_t *b = malloc(n);
    if (!b)
        vat_fatal("out of memory");
    BootHeader h;
    /* A copy in the buffer, made to say it lies at BOOT_BASE, so that the
     * same kernel gives the same bytes whatever address it was built at. */
    Template copy = *t;
    copy.bytes = b + sizeof h;
    copy.symtab = (Value *)malloc(symbytes ? symbytes : 1);
    if (!copy.symtab)
        vat_fatal("out of memory");
    memcpy(copy.bytes, t->bytes, t->len);
    memcpy(copy.symtab, t->symtab, symbytes);
    template_relocate(&copy, BOOT_BASE, 0);
    memset(&h, 0, sizeof h);
    h.magic = BOOT_MAGIC;
    h.stamp = stamp;
    h.base = (uint64_t)copy.base;
    h.len = copy.len;
    h.lobby = copy.lobby;
    h.symcap = copy.symcap;
    h.symcount = copy.symcount;
    h.nmethods = (uint64_t)copy.nmethods;
    h.epoch = copy.epoch;
    for (int i = 0; i < WK_COUNT; i++)
        h.wk[i] = copy.wk[i];
    memcpy(b, &h, sizeof h);
    memcpy(b + sizeof h + copy.len, copy.symtab, symbytes);
    free(copy.symtab);
    *out = b;
    return n;
}

Template *template_load(const void *bytes, size_t n, uint64_t stamp)
{
    BootHeader h;
    if (!bytes || n < sizeof h)
        return NULL;
    memcpy(&h, bytes, sizeof h);
    if (h.magic != BOOT_MAGIC || h.stamp != stamp || (h.len & 7) ||
        h.symcap > (n - sizeof h) / sizeof(Value) ||
        h.len != n - sizeof h - h.symcap * sizeof(Value))
        return NULL;
    Template *t = calloc(1, sizeof *t);
    if (!t)
        vat_fatal("out of memory");
    template_room(t, (size_t)h.len, (size_t)h.symcap);
    memcpy(t->bytes, (const uint8_t *)bytes + sizeof h, t->len);
    memcpy(t->symtab, (const uint8_t *)bytes + sizeof h + t->len,
           h.symcap * sizeof(Value));
    t->base = (uintptr_t)h.base;
    t->lobby = h.lobby;
    for (int i = 0; i < WK_COUNT; i++)
        t->wk[i] = h.wk[i];
    t->symcap = (size_t)h.symcap;
    t->symcount = (size_t)h.symcount;
    t->nmethods = (int64_t)h.nmethods;
    t->epoch = h.epoch;
    template_relocate(t, (uintptr_t)t->bytes, 0);
    return t;
}

/* Start an empty vat on the shared kernel. It has a lobby of its own,
 * which is the one object of the kernel that every vat changes. */
void vat_share(Vat *v, const Template *t)
{
    v->shared_lo = (uintptr_t)t->bytes;
    v->shared_len = t->len;
    for (int i = 0; i < WK_COUNT; i++)
        v->wk[i] = t->wk[i];
    v->symtab = malloc(t->symcap * sizeof(Value));
    if (!v->symtab)
        vat_fatal("out of memory");
    memcpy(v->symtab, t->symtab, t->symcap * sizeof(Value));
    v->symcap = t->symcap;
    v->symcount = t->symcount;
    v->epoch = t->epoch;
    const Obj *lobby = OBJ(t->lobby);
    Obj *mine = vat_alloc(v, T_SLOTS, obj_size(lobby));
    memcpy(mine->f, lobby->f, obj_size(lobby) * sizeof(Value));
    /* The top level names itself (`lobby`): that is this one, not the
     * one it was copied from. */
    for (size_t i = 0; i < obj_size(lobby); i++)
        if (mine->f[i] == t->lobby)
            mine->f[i] = VAL(mine);
    v->lobby = VAL(mine);
}

/*
 * Make every reference to `old` refer to `replacement` instead. This is how
 * an object grows when it gains slots it has no room for. It costs one
 * collection, so objects that grow often are given spare capacity.
 */
void vat_become(Vat *v, Value old, Value replacement)
{
    OBJ(old)->hdr = (uint64_t)replacement | HDR_BECOME;
    vat_gc(v, 0);
}

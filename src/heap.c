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
    size_t bytes = 8 * (1 + obj_size(o));
    Obj *copy = (Obj *)v->to_top;
    memcpy(copy, o, bytes);
    v->to_top += bytes;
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
    v->exports = forward(v, v->exports);
    v->export_refs = forward(v, v->export_refs);
    v->pending = forward(v, v->pending);
    v->turn_promise = forward(v, v->turn_promise);
    v->turn_what = forward(v, v->turn_what);
    v->wait_name = forward(v, v->wait_name);
    v->halted = forward(v, v->halted);
    v->turn_extra = forward(v, v->turn_extra);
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

Obj *vat_alloc(Vat *v, int type, size_t nwords)
{
    size_t bytes = 8 * (1 + nwords);
    if (v->gc_stress || (size_t)(v->limit - v->top) < bytes)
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

Template *vat_capture(Vat *v)
{
    Template *t = calloc(1, sizeof *t);
    if (!t)
        vat_fatal("out of memory");
    vat_gc(v, 0); /* so that the copy holds live objects and nothing else */
    t->len = (size_t)(v->top - v->space);
    t->bytes = malloc(t->len);
    t->symtab = malloc(v->symcap * sizeof(Value));
    if (!t->bytes || !t->symtab)
        vat_fatal("out of memory");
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
    free(t->bytes);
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
 * Make every reference to `old` refer to `replacement` instead. This is how
 * an object grows when it gains slots it has no room for. It costs one
 * collection, so objects that grow often are given spare capacity.
 */
void vat_become(Vat *v, Value old, Value replacement)
{
    OBJ(old)->hdr = (uint64_t)replacement | HDR_BECOME;
    vat_gc(v, 0);
}

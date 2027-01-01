/*
 * wire.c - values as bytes, for crossing from one vat to another.
 *
 * Vats share no memory, so nothing in one heap may point into another. A
 * value that leaves a vat is written out here and read back in on the other
 * side. Two rules decide what is written:
 *
 *   WIRE_MESSAGE, for the arguments and answers of eventual sends. Data is
 *   copied: integers, floats, strings, symbols, nil, true, false, ports and
 *   arrays of these. Anything with behaviour or state of its own (an object,
 *   a block, a promise) stays where it is; the vat exports it, and what
 *   travels is a far reference to it. A far reference that returns to the
 *   vat it points into becomes the object again.
 *
 *   WIRE_COPY, for the object a new vat is started from. Everything
 *   reachable is copied, methods and maps included, so the new vat depends
 *   on nothing in the old one. The exceptions are the kernel's own objects,
 *   which are written by name and resolve to the new vat's own; and blocks
 *   and promises, which cannot leave the turn they belong to and arrive as
 *   far references.
 *
 * Arrays, and in WIRE_COPY objects, maps and methods, are written once.
 * A second reference to one is written as its number, so shared and cyclic
 * structure comes out the other side with the same shape.
 *
 * The format is private to one running environment. It is the starting point
 * for the snapshot format of M3, which adds a version and a byte order.
 *
 *   n t f            nil, true, false
 *   i <8>            small integer
 *   d <8>            float
 *   s <len> bytes    string            y <len> bytes   symbol
 *   a <n> values     array (numbered)  b <index>       an earlier numbered thing
 *   r <vat> <id>     far reference     P <len> name <id>   port
 *   V <vat>          a vat, as an object
 *   o <n> map values object (numbered) M <n> 3n values     map (numbered)
 *   m fields         method (numbered) B <len> bytes       bytecode
 *   c <n>            a fresh array of n nils (a method's caches)
 *   w <index>        one of the vat's well-known objects
 *   W <len> name     the object `traits name`      L   the lobby
 */
#include "vm.h"

#include <stdlib.h>

#define MAX_DEPTH 4000
#define NEED_ROOM 1

/* ---------------------------------------------------------------- writing */

static void put(Wire *w, const void *p, size_t n)
{
    if (w->n + n > w->cap) {
        size_t cap = w->cap ? w->cap * 2 : 256;
        while (cap < w->n + n)
            cap *= 2;
        uint8_t *q = realloc(w->p, cap);
        if (!q)
            vat_fatal("out of memory");
        w->p = q;
        w->cap = cap;
    }
    memcpy(w->p + w->n, p, n);
    w->n += n;
}

static void put8(Wire *w, int b)
{
    uint8_t x = (uint8_t)b;
    put(w, &x, 1);
}

static void put32(Wire *w, uint32_t x) { put(w, &x, sizeof x); }
static void put64(Wire *w, uint64_t x) { put(w, &x, sizeof x); }

void wire_text(Wire *w, int tag, const char *s, size_t len)
{
    put8(w, tag);
    put32(w, (uint32_t)len);
    put(w, s, len);
}

void wire_int(Wire *w, int64_t x)
{
    put8(w, 'i');
    put64(w, (uint64_t)x);
}

void wire_array(Wire *w, uint32_t n)
{
    put8(w, 'a');
    put32(w, n);
    w->memo++;
}

/* The objects written so far, by address. Nothing moves while a value is
 * being written, because writing does not allocate. Most messages hold a
 * handful of arrays at most, so the first few are kept in a short list and
 * a hash table is built only for a larger structure. */
#define SEEN_FEW 8
typedef struct Seen {
    const Obj *few[SEEN_FEW];
    uint32_t few_vals[SEEN_FEW];
    const Obj **keys;
    uint32_t *vals;
    size_t cap, count;
} Seen;

static size_t seen_slot(const Seen *s, const Obj *o)
{
    size_t i = (size_t)(((uintptr_t)o >> 3) * 0x9E3779B97F4A7C15ull) & (s->cap - 1);
    while (s->keys[i] && s->keys[i] != o)
        i = (i + 1) & (s->cap - 1);
    return i;
}

static void seen_grow(Seen *s)
{
    Seen old = *s;
    s->cap = old.cap ? old.cap * 2 : 64;
    s->keys = calloc(s->cap, sizeof *s->keys);
    s->vals = calloc(s->cap, sizeof *s->vals);
    if (!s->keys || !s->vals)
        vat_fatal("out of memory");
    for (size_t i = 0; i < old.cap; i++)
        if (old.keys[i]) {
            size_t j = seen_slot(s, old.keys[i]);
            s->keys[j] = old.keys[i];
            s->vals[j] = old.vals[i];
        }
    if (!old.cap)
        for (size_t i = 0; i < SEEN_FEW; i++) {
            size_t j = seen_slot(s, old.few[i]);
            s->keys[j] = old.few[i];
            s->vals[j] = old.few_vals[i];
        }
    free(old.keys);
    free(old.vals);
}

/* Returns 1 with a back-reference written if `o` was written before;
 * otherwise numbers it and returns 0. */
static int seen_before(Wire *w, const Obj *o)
{
    Seen *s = w->seen;
    if (!s->cap) {
        for (size_t i = 0; i < s->count; i++)
            if (s->few[i] == o) {
                put8(w, 'b');
                put32(w, s->few_vals[i]);
                return 1;
            }
        if (s->count < SEEN_FEW) {
            s->few[s->count] = o;
            s->few_vals[s->count++] = w->memo++;
            return 0;
        }
        seen_grow(s);
    } else if ((s->count + 1) * 2 > s->cap) {
        seen_grow(s);
    }
    size_t i = seen_slot(s, o);
    if (s->keys[i]) {
        put8(w, 'b');
        put32(w, s->vals[i]);
        return 1;
    }
    s->keys[i] = o;
    s->vals[i] = w->memo++;
    s->count++;
    return 0;
}

/* The export id of `x`, adding it if there is room; 0 if there is not. A
 * place given up earlier is used again before the table grows. */
static int64_t export_find(Vat *v, Value x)
{
    Obj *t = v->exports == V_NIL ? NULL : OBJ(v->exports);
    int64_t spare = -1;
    for (int64_t i = 0; i < v->nexports; i++) {
        if (t->f[i] == x)
            return i + 1;
        if (t->f[i] == V_NIL && spare < 0)
            spare = i;
    }
    if (spare < 0) {
        if (!t || (size_t)v->nexports == obj_size(t))
            return 0;
        spare = v->nexports++;
    }
    t->f[spare] = x;
    OBJ(v->export_refs)->f[spare] = MK_INT(0);
    return spare + 1;
}

static void exports_grow(Vat *v)
{
    size_t old = v->exports == V_NIL ? 0 : obj_size(OBJ(v->exports));
    size_t cap = old ? old * 2 : 8;
    Obj *t = vat_alloc_values(v, T_ARRAY, cap);
    if (old)
        memcpy(t->f, OBJ(v->exports)->f, old * sizeof(Value));
    v->exports = VAL(t);
    Obj *r = vat_alloc_values(v, T_ARRAY, cap);
    if (old)
        memcpy(r->f, OBJ(v->export_refs)->f, old * sizeof(Value));
    v->export_refs = VAL(r);
}

/* An export that C code refers to by number: the first object of a vat, a
 * supervisor. Nothing counts those references, so it is never given up. */
int64_t vat_export(Vat *v)
{
    for (;;) {
        int64_t id = export_find(v, ST(0));
        if (id) {
            OBJ(v->export_refs)->f[id - 1] = MK_INT(-1);
            return id;
        }
        exports_grow(v);
    }
}

/* What a number stands for that others have for something here: an export,
 * nil if it was given up, and for 0 what every vat has (vat_traits_prim). */
Value vat_exported(const Vat *v, int64_t id)
{
    if (id == 0)
        return v->wk[WK_TRAITS];
    return id >= 1 && id <= v->nexports ? OBJ(v->exports)->f[id - 1] : V_NIL;
}

int64_t exports_live(const Vat *v)
{
    int64_t n = 0;
    for (int64_t i = 0; i < v->nexports; i++)
        n += OBJ(v->exports)->f[i] != V_NIL;
    return n;
}

/* ------------------------------------------- far references a vat holds */

/*
 * A vat has one T_FAR object for each thing in another vat that it refers
 * to, however many times it was handed the reference. The table below
 * finds that object. It does not keep it alive: after a collection the
 * table is rebuilt from the objects that survived, and for each that did
 * not, the vat it pointed into is told how many references are gone.
 */
static size_t far_slot(const Value *tab, size_t cap, int64_t vat, int64_t id)
{
    size_t i = (size_t)(((uint64_t)vat * 0x9E3779B97F4A7C15u) ^
                        ((uint64_t)id * 0xC2B2AE3D27D4EB4Fu)) &
               (cap - 1);
    while (tab[i]) {
        const Obj *o = OBJ(tab[i]);
        if (INT_VAL(o->f[FAR_VAT]) == vat && INT_VAL(o->f[FAR_ID]) == id)
            break;
        i = (i + 1) & (cap - 1);
    }
    return i;
}

static void fars_put(Vat *v, Value far)
{
    if ((v->nfars + 1) * 2 > v->capfars) {
        size_t cap = v->capfars ? v->capfars * 2 : 16;
        Value *tab = calloc(cap, sizeof *tab);
        if (!tab)
            vat_fatal("out of memory");
        for (size_t i = 0; i < v->capfars; i++)
            if (v->fars[i]) {
                const Obj *o = OBJ(v->fars[i]);
                tab[far_slot(tab, cap, INT_VAL(o->f[FAR_VAT]),
                             INT_VAL(o->f[FAR_ID]))] = v->fars[i];
            }
        free(v->fars);
        v->fars = tab;
        v->capfars = cap;
    }
    const Obj *o = OBJ(far);
    v->fars[far_slot(v->fars, v->capfars, INT_VAL(o->f[FAR_VAT]),
                     INT_VAL(o->f[FAR_ID]))] = far;
    v->nfars++;
}

/* The far reference to export `id` of `vat`, having been handed it `weight`
 * more times. */
Value far_make(Vat *v, int vat, int64_t id, int weight)
{
    if (v->capfars) {
        Value found = v->fars[far_slot(v->fars, v->capfars, vat, id)];
        if (found) {
            Obj *o = OBJ(found);
            o->f[FAR_WEIGHT] = MK_INT(INT_VAL(o->f[FAR_WEIGHT]) + weight);
            return found;
        }
    }
    Obj *o = vat_alloc_values(v, T_FAR, FAR_SIZE);
    o->f[FAR_VAT] = MK_INT(vat);
    o->f[FAR_ID] = MK_INT(id);
    o->f[FAR_WEIGHT] = MK_INT(weight);
    fars_put(v, VAL(o));
    return VAL(o);
}

/* Called by the collector once everything reachable has been copied and
 * before the old space is given back. A header whose low bits are clear
 * is the address the object was copied to; any other object is dead, and
 * can still be read. */
void fars_sweep(Vat *v)
{
    if (!v->capfars)
        return;
    Value *tab = calloc(v->capfars, sizeof *tab);
    if (!tab)
        vat_fatal("out of memory");
    size_t n = 0;
    for (size_t i = 0; i < v->capfars; i++) {
        if (!v->fars[i])
            continue;
        const Obj *o = OBJ(v->fars[i]);
        if ((o->hdr & 7u) == 0) {
            Value moved = (Value)o->hdr;
            const Obj *m = OBJ(moved);
            tab[far_slot(tab, v->capfars, INT_VAL(m->f[FAR_VAT]),
                         INT_VAL(m->f[FAR_ID]))] = moved;
            n++;
        } else if (INT_VAL(o->f[FAR_WEIGHT]) > 0) {
            refs_post(v, (int)INT_VAL(o->f[FAR_VAT]),
                      INT_VAL(o->f[FAR_ID]), -INT_VAL(o->f[FAR_WEIGHT]));
        }
    }
    free(v->fars);
    v->fars = tab;
    v->nfars = n;
}

/* The table again, for memory that has just been read back from a file. */
void fars_rebuild(Vat *v)
{
    free(v->fars);
    v->fars = NULL;
    v->nfars = v->capfars = 0;
    for (uint8_t *scan = v->space; scan < v->top;) {
        Obj *o = (Obj *)scan;
        if (obj_type(o) == T_FAR)
            fars_put(v, VAL(o));
        scan += 8 * (1 + obj_size(o));
    }
}

/* A vat that is ending gives up everything it referred to. */
void fars_release(Vat *v)
{
    for (size_t i = 0; i < v->capfars; i++)
        if (v->fars[i]) {
            const Obj *o = OBJ(v->fars[i]);
            if (INT_VAL(o->f[FAR_WEIGHT]) > 0)
                refs_post(v, (int)INT_VAL(o->f[FAR_VAT]),
                          INT_VAL(o->f[FAR_ID]), -INT_VAL(o->f[FAR_WEIGHT]));
        }
    free(v->fars);
    v->fars = NULL;
    v->nfars = v->capfars = 0;
}

/* Carry out what other vats have said about this one's exports. An export
 * with no reference left is given up: the object is no longer held for
 * anyone outside, and its place in the table can be used again. */
void refs_apply(Vat *v)
{
    /* Other vats add to this list: it is the environment's, like a mailbox,
     * and on several threads what is read of it was taken when the slice
     * began. */
    int threaded = v->env->threaded;
    RefNote **head = threaded ? &v->gotref_head : &v->refs_head;
    RefNote **tail = threaded ? &v->gotref_tail : &v->refs_tail;
    for (;;) {
        RefNote *n = *head;
        if (!n)
            break;
        *head = n->next;
        if (!*head)
            *tail = NULL;
        if (n->id >= 1 && n->id <= v->nexports) {
            Obj *e = OBJ(v->exports), *r = OBJ(v->export_refs);
            int64_t i = n->id - 1;
            int64_t count = IS_INT(r->f[i]) ? INT_VAL(r->f[i]) : 0;
            if (e->f[i] == V_NIL || count < 0) {
                /* given up already, or never to be */
            } else if (n->delta == REF_PIN) {
                r->f[i] = MK_INT(-1);
            } else if (count + n->delta > 0) {
                r->f[i] = MK_INT(count + n->delta);
            } else {
                e->f[i] = V_NIL;
                r->f[i] = MK_INT(0);
            }
        }
        free(n);
    }
}

static int put_far(Vat *v, Wire *w, Value x)
{
    int64_t id = export_find(v, x);
    if (!id)
        return NEED_ROOM;
    /* One more reference to it is on its way to someone. */
    Obj *r = OBJ(v->export_refs);
    if (INT_VAL(r->f[id - 1]) >= 0)
        r->f[id - 1] = MK_INT(INT_VAL(r->f[id - 1]) + 1);
    put8(w, 'r');
    put32(w, (uint32_t)v->id);
    put64(w, (uint64_t)id);
    return 0;
}

/* The kernel's objects are the same in every vat, so they go by name. */
static int put_well_known(Vat *v, Wire *w, Value x)
{
    if (x == v->lobby) {
        put8(w, 'L');
        return 1;
    }
    for (int i = 0; i <= WK_EMPTY_MAP; i++)
        if (v->wk[i] == x) {
            put8(w, 'w');
            put8(w, i);
            return 1;
        }
    Obj *t = OBJ(v->wk[WK_TRAITS]);
    Obj *m = OBJ(t->f[0]);
    for (int64_t i = 0; i < MAP_N(m); i++)
        if (t->f[1 + i] == x) {
            Obj *name = OBJ(MAP_NAME(m, i));
            wire_text(w, 'W', bytes_ptr(name), bytes_len(name));
            return 1;
        }
    return 0;
}

static int enc(Vat *v, Wire *w, Value x, int mode, int depth)
{
    int r;
    if (IS_INT(x)) {
        put8(w, 'i');
        put64(w, (uint64_t)INT_VAL(x));
        return 0;
    }
    if (x == V_NIL || x == V_TRUE || x == V_FALSE) {
        put8(w, x == V_NIL ? 'n' : x == V_TRUE ? 't' : 'f');
        return 0;
    }
    if (depth > MAX_DEPTH)
        return vat_error(v, KIND("crossing") "a value nested this deeply cannot leave its vat");
    Obj *o = OBJ(x);
    size_t n = obj_size(o);
    switch (obj_type(o)) {
    case T_STRING:
        wire_text(w, 's', bytes_ptr(o), bytes_len(o));
        return 0;
    case T_BYTES:
        wire_text(w, 'B', bytes_ptr(o), bytes_len(o));
        return 0;
    case T_SYMBOL:
        wire_text(w, 'y', bytes_ptr(o), bytes_len(o));
        return 0;
    case T_FLOAT:
        put8(w, 'd');
        put64(w, (uint64_t)o->f[0]);
        return 0;
    case T_ARRAY:
    case T_LARGE:
        if (seen_before(w, o))
            return 0;
        put8(w, obj_type(o) == T_ARRAY ? 'a' : 'I');
        put32(w, (uint32_t)n);
        for (size_t i = 0; i < n; i++)
            if ((r = enc(v, w, o->f[i], mode, depth + 1)) != 0)
                return r;
        return 0;
    case T_PORT: {
        Obj *name = OBJ(o->f[PORT_NAME]);
        wire_text(w, 'P', bytes_ptr(name), bytes_len(name));
        put64(w, (uint64_t)INT_VAL(o->f[PORT_ID]));
        return 0;
    }
    case T_VAT:
        put8(w, 'V');
        put32(w, (uint32_t)INT_VAL(o->f[VAT_ID]));
        return 0;
    case T_FAR:
        /* Passing on a reference to something in a third vat: that vat
         * is told there is one more, before the one it goes to can
         * possibly give it up. */
        refs_post(v, (int)INT_VAL(o->f[FAR_VAT]),
                  INT_VAL(o->f[FAR_ID]), 1);
        put8(w, 'r');
        put32(w, (uint32_t)INT_VAL(o->f[FAR_VAT]));
        put64(w, (uint64_t)INT_VAL(o->f[FAR_ID]));
        return 0;
    default:
        break;
    }
    if (mode == WIRE_MESSAGE)
        return put_far(v, w, x);

    switch (obj_type(o)) {
    case T_SLOTS: {
        if (put_well_known(v, w, x) || seen_before(w, o))
            return 0;
        size_t slots = (size_t)MAP_N(OBJ(o->f[0]));
        put8(w, 'o');
        put32(w, (uint32_t)slots);
        for (size_t i = 0; i <= slots; i++)
            if ((r = enc(v, w, o->f[i], mode, depth + 1)) != 0)
                return r;
        return 0;
    }
    case T_MAP:
        if (put_well_known(v, w, x) || seen_before(w, o))
            return 0;
        put8(w, 'M');
        put32(w, (uint32_t)MAP_N(o));
        for (size_t i = 1; i < 1 + 3 * (size_t)MAP_N(o); i++)
            if ((r = enc(v, w, o->f[i], mode, depth + 1)) != 0)
                return r;
        return 0;
    case T_METHOD:
        if (seen_before(w, o))
            return 0;
        put8(w, 'm');
        for (int i = 0; i < M_SIZE; i++) {
            if (i == M_CACHES) {
                /* Caches belong to the vat that fills them. */
                put8(w, 'c');
                put32(w, IS_INT(o->f[i]) ? (uint32_t)(INT_VAL(o->f[i]) & 255)
                         : o->f[i] == V_NIL ? 0
                         : (uint32_t)(obj_size(OBJ(o->f[i])) / IC_WORDS));
            } else if ((r = enc(v, w, o->f[i], mode, depth + 1)) != 0) {
                return r;
            }
        }
        return 0;
    default: /* blocks, promises, contexts */
        return put_far(v, w, x);
    }
}

int wire_encode(Vat *v, Wire *w, int mode)
{
    size_t start = w->n;
    uint32_t memo = w->memo;
    for (;;) {
        Seen seen;
        seen.keys = NULL;
        seen.vals = NULL;
        seen.cap = seen.count = 0;
        w->seen = &seen;
        int r = enc(v, w, ST(0), mode, 0);
        w->seen = NULL;
        free(seen.keys);
        free(seen.vals);
        if (r <= 0)
            return r;
        /* The export table was full. Make room, which may move the value,
         * and write it again from the start. */
        w->n = start;
        w->memo = memo;
        exports_grow(v);
    }
}

void wire_free(Wire *w)
{
    free(w->p);
    memset(w, 0, sizeof *w);
}

/* ---------------------------------------------------------------- reading */

/*
 * Numbered things are kept in an array that sits on the root stack while
 * reading, and each one is entered there the moment it is allocated. That
 * roots everything under construction and is also how a back-reference,
 * even one to an enclosing object, is resolved.
 */
typedef struct Reader {
    Vat *v;
    const uint8_t *p, *end;
    int base; /* where on the root stack the array is */
    uint32_t next;
} Reader;

static void need(Reader *r, size_t n)
{
    if ((size_t)(r->end - r->p) < n)
        vat_fatal("a message between vats is cut short");
}

static int get8(Reader *r)
{
    need(r, 1);
    return *r->p++;
}

static uint32_t get32(Reader *r)
{
    uint32_t x;
    need(r, sizeof x);
    memcpy(&x, r->p, sizeof x);
    r->p += sizeof x;
    return x;
}

static uint64_t get64(Reader *r)
{
    uint64_t x;
    need(r, sizeof x);
    memcpy(&x, r->p, sizeof x);
    r->p += sizeof x;
    return x;
}

static const char *get_text(Reader *r, size_t *len)
{
    *len = get32(r);
    need(r, *len);
    const char *s = (const char *)r->p;
    r->p += *len;
    return s;
}

#define NUMBERED(r, i) (OBJ((r)->v->stack[(r)->base])->f[i])

static Value dec(Reader *r)
{
    Vat *v = r->v;
    size_t len;
    const char *s;
    int tag = get8(r);
    switch (tag) {
    case 'n':
        return V_NIL;
    case 't':
        return V_TRUE;
    case 'f':
        return V_FALSE;
    case 'i':
        return MK_INT((int64_t)get64(r));
    case 'd': {
        Obj *o = vat_alloc(v, T_FLOAT, 1);
        o->f[0] = (Value)get64(r);
        return VAL(o);
    }
    case 's':
        s = get_text(r, &len);
        return str_new(v, s, len);
    case 'y':
        s = get_text(r, &len);
        return sym_intern(v, s, len);
    case 'B': {
        s = get_text(r, &len);
        Obj *o = bytes_alloc(v, T_BYTES, len);
        memcpy(bytes_ptr(o), s, len);
        return VAL(o);
    }
    case 'b':
        return NUMBERED(r, get32(r));
    case 'c': {
        /* how many send sites: the caches are made when it first runs */
        uint32_t sites = get32(r);
        return sites ? MK_INT(sites) : V_NIL;
    }
    case 'r': {
        int vat = (int)get32(r);
        int64_t id = (int64_t)get64(r);
        if (vat == v->id) {
            /* A reference come home is the object itself, and one
             * reference fewer is out. That is noted in order with what
             * the other vats say, not at once: the vat that passed it
             * here may have said "one more" and not yet been heard. */
            if (id >= 1 && id <= v->nexports)
                refs_post(v, v->id, id, -1);
            return vat_exported(v, id);
        }
        return far_make(v, vat, id, 1);
    }
    case 'P': {
        s = get_text(r, &len);
        int64_t id = (int64_t)get64(r);
        PUSH(sym_intern(v, s, len));
        Obj *o = vat_alloc_values(v, T_PORT, PORT_SIZE);
        o->f[PORT_NAME] = ST(0);
        o->f[PORT_ID] = MK_INT(id);
        POPN(1);
        return VAL(o);
    }
    case 'V': {
        Obj *o = vat_alloc_values(v, T_VAT, VAT_SIZE);
        o->f[VAT_ID] = MK_INT((int64_t)get32(r));
        return VAL(o);
    }
    case 'w':
        return v->wk[get8(r)];
    case 'L':
        return v->lobby;
    case 'W': {
        s = get_text(r, &len);
        Value name = sym_intern(v, s, len);
        Obj *t = OBJ(v->wk[WK_TRAITS]);
        Obj *m = OBJ(t->f[0]);
        for (int64_t i = 0; i < MAP_N(m); i++)
            if (MAP_NAME(m, i) == name)
                return t->f[1 + i];
        return V_NIL;
    }
    case 'a':
    case 'I':
    case 'o':
    case 'M':
    case 'm': {
        uint32_t n = tag == 'm' ? M_SIZE : get32(r);
        uint32_t at = r->next++;
        size_t first = 0, count = n;
        Obj *o;
        if (tag == 'a' || tag == 'I') {
            o = vat_alloc_values(v, tag == 'a' ? T_ARRAY : T_LARGE, n);
        } else if (tag == 'o') {
            o = vat_alloc_values(v, T_SLOTS, 1 + (size_t)n);
            count = 1 + (size_t)n;
        } else if (tag == 'M') {
            o = vat_alloc_values(v, T_MAP, 1 + 3 * (size_t)n);
            o->f[0] = MK_INT(n);
            first = 1;
            count = 1 + 3 * (size_t)n;
        } else {
            o = vat_alloc_values(v, T_METHOD, M_SIZE);
        }
        NUMBERED(r, at) = VAL(o);
        for (size_t i = first; i < count; i++) {
            Value x = dec(r);
            OBJ(NUMBERED(r, at))->f[i] = x;
        }
        return NUMBERED(r, at);
    }
    default:
        vat_fatal("a message between vats is malformed");
        return V_NIL;
    }
}

Value wire_decode(Vat *v, const uint8_t *p, size_t len, uint32_t memo)
{
    Reader r;
    r.v = v;
    r.p = p;
    r.end = p + len;
    r.next = 0;
    PUSH(VAL(vat_alloc_values(v, T_ARRAY, memo)));
    r.base = v->nstack - 1;
    Value x = dec(&r);
    POPN(1);
    return x;
}

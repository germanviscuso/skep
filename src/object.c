/*
 * object.c - strings, symbols, floats, slot objects and message lookup.
 */
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ raw objects */

Obj *bytes_alloc(Vat *v, int type, size_t len)
{
    size_t words = 2 + (len + 1 + 7) / 8;
    Obj *o = vat_alloc(v, type, words);
    memset(o->f, 0, words * 8);
    o->f[0] = (Value)len;
    o->f[1] = (Value)len;
    return o;
}

/* ------------------------------------------------------------------ text */

/*
 * How many bytes the character at `s` takes, of `n` that are there. If
 * there is none (bytes that are not UTF-8) `*bad` is set, and the answer is
 * how many of them are given up together: those that could have begun one,
 * as every decoder of the web does it.
 */
static size_t utf8_step(const unsigned char *s, size_t n, int *bad)
{
    unsigned c = s[0], lo = 0x80, hi = 0xBF;
    size_t more, i;
    *bad = 0;
    if (c < 0x80)
        return 1;
    if (c >= 0xC2 && c <= 0xDF) {
        more = 1;
    } else if (c >= 0xE0 && c <= 0xEF) {
        more = 2;
        if (c == 0xE0)
            lo = 0xA0; /* or it could have been shorter */
        if (c == 0xED)
            hi = 0x9F; /* the halves of UTF-16 are no characters */
    } else if (c >= 0xF0 && c <= 0xF4) {
        more = 3;
        if (c == 0xF0)
            lo = 0x90;
        if (c == 0xF4)
            hi = 0x8F; /* the last there is, 10FFFF */
    } else {
        *bad = 1;
        return 1;
    }
    for (i = 1; i <= more; i++) {
        if (i >= n || s[i] < lo || s[i] > hi) {
            *bad = 1;
            return i;
        }
        lo = 0x80;
        hi = 0xBF;
    }
    return i;
}

/* How many of the first bytes are ASCII. */
static size_t ascii_run(const char *s, size_t len)
{
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t w;
        memcpy(&w, s + i, 8);
        if (w & 0x8080808080808080u)
            break;
    }
    while (i < len && !((unsigned char)s[i] & 0x80))
        i++;
    return i;
}

/* The characters in bytes that are known to be UTF-8. */
size_t utf8_count(const char *s, size_t len)
{
    size_t n = 0;
    for (size_t i = 0; i < len; i++)
        n += ((unsigned char)s[i] & 0xC0) != 0x80;
    return n;
}

/* `len`, or less where that would cut a character in two. */
size_t utf8_whole(const char *s, size_t len)
{
    size_t i = len;
    while (i > 0 && len - i < 3 && ((unsigned char)s[i - 1] & 0xC0) == 0x80)
        i--;
    if (i > 0 && (unsigned char)s[i - 1] >= 0xC0) {
        int bad;
        size_t n = utf8_step((const unsigned char *)s + i - 1, len - i + 1, &bad);
        if (bad && n == len - i + 1)
            return i - 1;
    }
    return len;
}

/* The number of the character at `s`, and in `*n` its bytes. */
long utf8_code(const char *s, size_t *n)
{
    const unsigned char *u = (const unsigned char *)s;
    if (u[0] < 0x80) {
        *n = 1;
        return u[0];
    }
    *n = u[0] < 0xE0 ? 2 : u[0] < 0xF0 ? 3 : 4;
    long c = u[0] & (0xFF >> (*n + 1));
    for (size_t i = 1; i < *n; i++)
        c = (c << 6) | (u[i] & 0x3F);
    return c;
}

/*
 * A text is asked for its characters by their places, and in UTF-8 those
 * are not where a multiplication says. For one that is all ASCII they are,
 * and it is known by having as many characters as bytes. Any other of more
 * than PLACES characters has a table after its bytes: where each PLACES-th
 * character begins. So finding one is looking at PLACES characters at most.
 * The table is made with the text, which never changes; nothing is ever
 * remembered in it later, since vats on several threads share texts.
 */
#define PLACES 32

static size_t table_size(size_t len, size_t chars)
{
    return chars == len || !chars ? 0 : (chars - 1) / PLACES;
}

static Value *table_of(const Obj *o)
{
    return (Value *)&o->f[2 + (bytes_len(o) + 1 + 7) / 8];
}

/* Room for a text of so many bytes and characters. When the bytes are in
 * it, str_filled has to be called, before anything else is done. */
Obj *str_alloc(Vat *v, size_t len, size_t chars)
{
    size_t words = 2 + (len + 1 + 7) / 8 + table_size(len, chars);
    Obj *o = vat_alloc(v, T_STRING, words);
    memset(o->f, 0, words * 8);
    o->f[0] = (Value)len;
    o->f[1] = (Value)chars;
    return o;
}

void str_filled(Obj *o)
{
    size_t n = table_size(bytes_len(o), str_places(o)), i = 0, k = 0;
    const char *s = bytes_ptr(o);
    Value *table = table_of(o);
    if (!n)
        return;
    for (size_t t = 0; t < n; i++) {
        if (((unsigned char)s[i] & 0xC0) == 0x80)
            continue;
        if (k++ == (t + 1) * PLACES)
            table[t++] = (Value)i;
    }
}

/* Where the character begins that has `i` before it, in bytes; the end, if
 * there are no more than that. Of bytes, and of ASCII, it is `i`. */
size_t str_place(const Obj *o, size_t i)
{
    size_t len = bytes_len(o);
    if (str_places(o) == len)
        return i;
    if (i >= str_places(o))
        return len;
    size_t at = i / PLACES ? (size_t)table_of(o)[i / PLACES - 1] : 0;
    const char *s = (const char *)&o->f[2];
    for (i %= PLACES; i > 0; i--) {
        at++;
        while (((unsigned char)s[at] & 0xC0) == 0x80)
            at++;
    }
    return at;
}

/*
 * A text of these bytes. What is not UTF-8 in them becomes U+FFFD, the
 * character for what could not be read, so that a text is always one.
 * `s` must not point into the heap: the allocation may move it.
 */
Value str_new(Vat *v, const char *s, size_t len)
{
    size_t start = ascii_run(s, len), chars = start, size = start, n;
    int bad;
    for (size_t i = start; i < len; i += n) {
        n = utf8_step((const unsigned char *)s + i, len - i, &bad);
        size += bad ? 3 : n;
        chars++;
    }
    Obj *o = str_alloc(v, size, chars);
    char *to = bytes_ptr(o);
    memcpy(to, s, start);
    to += start;
    for (size_t i = start; i < len; i += n) {
        n = utf8_step((const unsigned char *)s + i, len - i, &bad);
        if (bad) {
            memcpy(to, "\xEF\xBF\xBD", 3);
            to += 3;
        } else {
            memcpy(to, s + i, n);
            to += n;
        }
    }
    str_filled(o);
    return VAL(o);
}

Value bytes_new(Vat *v, const char *s, size_t len)
{
    Obj *o = bytes_alloc(v, T_BYTES, len);
    memcpy(bytes_ptr(o), s, len);
    return VAL(o);
}

Value float_new(Vat *v, double d)
{
    Obj *o = vat_alloc(v, T_FLOAT, 1);
    memcpy(&o->f[0], &d, sizeof d);
    return VAL(o);
}

double float_val(Value x)
{
    double d;
    memcpy(&d, &OBJ(x)->f[0], sizeof d);
    return d;
}

/* ---------------------------------------------------------------- symbols */

static uint64_t hash_bytes(const char *s, size_t len)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ull;
    }
    return h;
}

static void symtab_grow(Vat *v)
{
    size_t ncap = v->symcap ? v->symcap * 2 : 64;
    Value *nt = calloc(ncap, sizeof(Value));
    if (!nt)
        vat_fatal("out of memory");
    for (size_t i = 0; i < v->symcap; i++) {
        Value s = v->symtab[i];
        if (!s)
            continue;
        size_t j = (size_t)OBJ(s)->f[1] & (ncap - 1);
        while (nt[j])
            j = (j + 1) & (ncap - 1);
        nt[j] = s;
    }
    free(v->symtab);
    v->symtab = nt;
    v->symcap = ncap;
}

static int sym_order(const void *x, const void *y)
{
    Obj *a = OBJ(*(const Value *)x), *b = OBJ(*(const Value *)y);
    if (a->f[1] != b->f[1])
        return (uint64_t)a->f[1] < (uint64_t)b->f[1] ? -1 : 1;
    size_t m = bytes_len(a), n = bytes_len(b);
    int r = memcmp(bytes_ptr(a), bytes_ptr(b), m < n ? m : n);
    return r ? r : m < n ? -1 : m > n;
}

/* Lay the table out by what is in it and not by which symbol was made
 * first: of two that want one place, the first takes it. */
void symtab_settle(Vat *v)
{
    Value *all = malloc((v->symcount + 1) * sizeof *all);
    if (!all)
        vat_fatal("out of memory");
    size_t n = 0;
    for (size_t i = 0; i < v->symcap; i++)
        if (v->symtab[i])
            all[n++] = v->symtab[i];
    qsort(all, n, sizeof *all, sym_order);
    memset(v->symtab, 0, v->symcap * sizeof *v->symtab);
    for (size_t i = 0; i < n; i++) {
        size_t j = (size_t)OBJ(all[i])->f[1] & (v->symcap - 1);
        while (v->symtab[j])
            j = (j + 1) & (v->symcap - 1);
        v->symtab[j] = all[i];
    }
    free(all);
}

/* The symbol with these bytes in a table that has empty places, or 0. */
static Value sym_find(const Value *table, size_t cap, uint64_t h,
                      const char *s, size_t len)
{
    for (size_t j = (size_t)h & (cap - 1);; j = (j + 1) & (cap - 1)) {
        Value e = table[j];
        if (!e)
            return 0;
        Obj *o = OBJ(e);
        if ((uint64_t)o->f[1] == h && bytes_len(o) == len &&
            memcmp(bytes_ptr(o), s, len) == 0)
            return e;
    }
}

/* A vat that shares the kernel has in its table the symbols it has made
 * itself. Those of the kernel are in the kernel's, which nothing changes:
 * there are thousands, and a vat would else have its own table of them to
 * keep, to go through at every collection and to write with every environment.
 * */
void symtab_take_shared(Vat *v)
{
    const Template *t = v->env->kernel;
    for (size_t i = 0; i < t->symcap; i++) {
        if (!t->symtab[i])
            continue;
        if ((v->symcount + 1) * 10 >= v->symcap * 7)
            symtab_grow(v);
        size_t j = (size_t)OBJ(t->symtab[i])->f[1] & (v->symcap - 1);
        while (v->symtab[j])
            j = (j + 1) & (v->symcap - 1);
        v->symtab[j] = t->symtab[i];
        v->symcount++;
    }
}

/* `s` must not point into the heap. */
Value sym_intern(Vat *v, const char *s, size_t len)
{
    uint64_t h = hash_bytes(s, len);
    if (v->shared_len) {
        const Template *t = v->env->kernel;
        Value e = sym_find(t->symtab, t->symcap, h, s, len);
        if (e)
            return e;
    }
    if ((v->symcount + 1) * 10 >= v->symcap * 7)
        symtab_grow(v);
    size_t mask = v->symcap - 1;
    Value known = sym_find(v->symtab, v->symcap, h, s, len);
    if (known)
        return known;
    /* Allocating may collect, which rewrites table entries in place but
     * never changes which positions are occupied; probe again afterwards. */
    Obj *o = bytes_alloc(v, T_SYMBOL, len);
    memcpy(bytes_ptr(o), s, len);
    o->f[1] = (Value)h;
    size_t j = (size_t)h & mask;
    while (v->symtab[j])
        j = (j + 1) & mask;
    v->symtab[j] = VAL(o);
    v->symcount++;
    return VAL(o);
}

/* ------------------------------------------------------------------ slots */

/*
 * Set slot `name` of `obj` to `value`, adding the slot if it is new. Returns
 * the object, which is a different Value if it had to grow.
 */
Value obj_set_slot(Vat *v, Value obj, Value name, int flags, Value value)
{
    if (is_shared(v, obj)) {
        vat_frozen(v);
        return 0; /* never a value: the caller has an error to raise */
    }
    v->epoch++; /* the object's shape is about to change */
    PUSH(obj);
    PUSH(name);
    PUSH(value);
    Value setter = V_NIL;
    if (flags & SLOT_ASSIGNABLE) {
        Obj *ns = OBJ(ST(1));
        size_t n = bytes_len(ns);
        char *tmp = malloc(n + 2);
        if (!tmp)
            vat_fatal("out of memory");
        memcpy(tmp, bytes_ptr(ns), n);
        tmp[n] = ':';
        setter = sym_intern(v, tmp, n + 1);
        free(tmp);
    }
    PUSH(setter); /* ST(0) setter, ST(1) value, ST(2) name, ST(3) obj */

    Obj *o = OBJ(ST(3));
    Obj *m = OBJ(o->f[0]);
    int64_t n = MAP_N(m), idx = -1;
    for (int64_t i = 0; i < n; i++)
        if (MAP_NAME(m, i) == ST(2))
            idx = i;
    int64_t nn = idx >= 0 ? n : n + 1;
    int64_t at = idx >= 0 ? idx : n;

    Obj *nm = vat_alloc_values(v, T_MAP, (size_t)(1 + 3 * nn));
    o = OBJ(ST(3));
    m = OBJ(o->f[0]);
    memcpy(&nm->f[1], &m->f[1], (size_t)(3 * n) * sizeof(Value));
    nm->f[0] = MK_INT(nn);
    MAP_NAME(nm, at) = ST(2);
    MAP_SETTER(nm, at) = ST(0);
    MAP_FLAGS(nm, at) = MK_INT(flags);

    int64_t cap = (int64_t)obj_size(o) - 1;
    if (at < cap) {
        o->f[0] = VAL(nm);
        o->f[1 + at] = ST(1);
    } else {
        PUSH(VAL(nm)); /* ST(0) map, ST(2) value, ST(4) obj */
        int64_t ncap = nn * 2 < 4 ? 4 : nn * 2;
        Obj *no = vat_alloc_values(v, T_SLOTS, (size_t)(1 + ncap));
        o = OBJ(ST(4));
        no->f[0] = ST(0);
        memcpy(&no->f[1], &o->f[1], (size_t)n * sizeof(Value));
        no->f[1 + at] = ST(2);
        vat_become(v, ST(4), VAL(no));
        POPN(1);
    }
    Value result = ST(3);
    POPN(4);
    return result;
}

/* ----------------------------------------------------------------- lookup */

/*
 * Parents are searched depth-first in slot order. Parent slots are ordinary
 * slots and can form cycles, so the search carries a budget of objects it may
 * visit; when the budget runs out the message counts as not understood.
 */
#define LOOKUP_BUDGET 512

static int lookup_in(Value obj, Value sel, int assigns, Lookup *out,
                     int *budget)
{
    if (!is_type(obj, T_SLOTS) || (*budget)-- <= 0)
        return 0;
    Obj *o = OBJ(obj);
    Obj *m = OBJ(o->f[0]);
    int64_t n = MAP_N(m), read = -1, write = -1;
    for (int64_t i = 0; i < n; i++) {
        if (MAP_NAME(m, i) == sel) {
            read = i;
            if (!assigns)
                break;
        } else if (MAP_SETTER(m, i) == sel) {
            write = i;
            if (assigns)
                break;
        }
    }
    /* An object may have both a slot `x` and a method written `x: n`. A
     * message is for the method, and an assignment for the slot. */
    int writes = write >= 0 && (assigns || read < 0);
    int64_t at = writes ? write : read;
    if (at >= 0) {
        out->kind = writes ? LK_WRITE : LK_READ;
        out->holder = obj;
        out->index = at;
        out->value = writes ? V_NIL : o->f[1 + at];
        out->flags = (int)INT_VAL(MAP_FLAGS(m, at));
        return 1;
    }
    for (int64_t i = 0; i < n; i++)
        if ((INT_VAL(MAP_FLAGS(m, i)) & SLOT_PARENT) &&
            lookup_in(o->f[1 + i], sel, assigns, out, budget))
            return 1;
    return 0;
}

/* The object where lookup starts for a given receiver. */
Value vat_behavior(Vat *v, Value x)
{
    if (IS_INT(x))
        return v->wk[WK_INTEGER];
    if (x == V_NIL)
        return v->wk[WK_NIL];
    if (x == V_TRUE)
        return v->wk[WK_TRUE];
    if (x == V_FALSE)
        return v->wk[WK_FALSE];
    switch (obj_type(OBJ(x))) {
    case T_SLOTS:
        return x;
    case T_FLOAT:
        return v->wk[WK_FLOAT];
    case T_LARGE:
        return v->wk[WK_LARGE];
    case T_STRING:
        return v->wk[WK_STRING];
    case T_BYTES:
        return v->wk[WK_BYTES];
    case T_SYMBOL:
        return v->wk[WK_SYMBOL];
    case T_ARRAY:
        return v->wk[WK_ARRAY];
    case T_BLOCK:
        return v->wk[WK_BLOCK];
    case T_PORT:
        return v->wk[WK_PORT];
    case T_FAR:
        return v->wk[WK_FAR];
    case T_PROMISE:
        return v->wk[WK_PROMISE];
    case T_VAT:
        return v->wk[WK_VAT];
    case T_CONTEXT:
        return v->wk[WK_CONTEXT];
    case T_HALT:
        return v->wk[WK_HALT];
    default:
        return v->wk[WK_OBJECT];
    }
}

/*
 * Find what `recv` does with selector `sel`: its own slots first, then its
 * parents depth-first, then the root object every lookup falls back to.
 * Lookup never allocates.
 */
static int look_up(Vat *v, Value recv, Value sel, int assigns, Lookup *out)
{
    int budget = LOOKUP_BUDGET;
    out->kind = LK_NONE;
    Value start = vat_behavior(v, recv);

    /* Say how an inline cache may key this lookup (see vm.h). */
    out->hopidx = -1;
    out->hopval = V_NIL;
    if (start == recv) {
        Obj *m = OBJ(OBJ(recv)->f[0]);
        int64_t n = MAP_N(m), parents = 0;
        for (int64_t i = 0; i < n; i++)
            if (INT_VAL(MAP_FLAGS(m, i)) & SLOT_PARENT) {
                parents++;
                out->hopidx = i;
                out->hopval = OBJ(recv)->f[1 + i];
            }
        out->key = parents <= 1 ? VAL(m) : 0;
    } else {
        out->key = start;
    }

    if (lookup_in(start, sel, assigns, out, &budget))
        return 1;
    budget = LOOKUP_BUDGET;
    if (start != v->wk[WK_OBJECT] &&
        lookup_in(v->wk[WK_OBJECT], sel, assigns, out, &budget))
        return 1;
    return 0;
}

int vat_lookup(Vat *v, Value recv, Value sel, Lookup *out)
{
    return look_up(v, recv, sel, 0, out);
}

/* The same for `x := value`, which looks for what has the slot: `sel` is
 * `x:`. */
int vat_lookup_assign(Vat *v, Value self, Value sel, Lookup *out)
{
    return look_up(v, self, sel, 1, out);
}

/* ------------------------------------- assignments to an object's own slot */

/* The slot's index, or -1 if it is not known. */
int64_t assigns_find(const Vat *v, Value map, Value setter)
{
    size_t at = ASSIGN_AT(map, setter);
    if (v->assigns.epoch != v->epoch)
        return -1;
    for (size_t i = at; i < at + ASSIGN_WAYS; i++)
        if (v->assigns.map[i] == map && v->assigns.setter[i] == setter)
            return v->assigns.index[i];
    return -1;
}

/* Keep it, first of its places; the one that was last there goes. */
void assigns_keep(Vat *v, Value map, Value setter, int64_t index)
{
    size_t at = ASSIGN_AT(map, setter);
    if (index > UINT16_MAX)
        return;
    if (v->assigns.epoch != v->epoch)
        assigns_forget(v);
    for (size_t i = at + ASSIGN_WAYS - 1; i > at; i--) {
        v->assigns.map[i] = v->assigns.map[i - 1];
        v->assigns.setter[i] = v->assigns.setter[i - 1];
        v->assigns.index[i] = v->assigns.index[i - 1];
    }
    v->assigns.map[at] = map;
    v->assigns.setter[at] = setter;
    v->assigns.index[at] = (uint16_t)index;
}

/*
 * What a message from another vat would come to: REACH_NONE if nothing
 * answers it, which is for notUnderstood:with: to deal with; REACH_OPEN for a
 * method. A name that begins with `_` is the vat's own whatever it is, a
 * slot that is no method is neither read nor set from outside, and a method
 * that is built in is closed unless its object opened it. What is done about
 * it is decided in Skep (`traits vat arrived:to:with:`).
 */
int outside_reach(Vat *v, Value recv, Value sel)
{
    /* Where an object's own method is, is kept with where its assignments go,
     * under a key that no symbol is. The method is looked at each time: two
     * objects of one shape may have different ones. */
    Value map = is_type(recv, T_SLOTS) ? OBJ(recv)->f[0] : 0;
    int64_t known = map ? assigns_find(v, map, sel + 1) : -1;
    Value m;
    if (known >= 0) {
        m = OBJ(recv)->f[1 + known];
    } else {
        Lookup lk;
        if (bytes_len(OBJ(sel)) && bytes_ptr(OBJ(sel))[0] == '_')
            return REACH_PRIVATE;
        /* What a promise came to, and crosses as the value itself. */
        if (!map && !is_type(recv, T_BLOCK) && !is_type(recv, T_ARRAY) &&
            !is_type(recv, T_METHOD) && !is_type(recv, T_CONTEXT))
            return REACH_OPEN;
        if (!vat_lookup(v, recv, sel, &lk))
            return REACH_NONE;
        m = lk.kind == LK_READ ? lk.value : V_NIL;
        if (is_type(m, T_METHOD) && map && lk.holder == recv)
            assigns_keep(v, map, sel + 1, lk.index);
    }
    if (!is_type(m, T_METHOD))
        return REACH_SLOT;
    return INT_VAL(OBJ(m)->f[M_FLAGS]) & METHOD_CLOSED ? REACH_CLOSED
                                                       : REACH_OPEN;
}

/* A short description of a value for error messages. */
/*
 * Describe a value for an error message. Where the description shows the
 * value itself, a second form that shows only its kind is given as well,
 * between marks that vat_error and vat_plain_string take apart. A string's
 * control characters are not shown, so its content cannot pass for a mark.
 */
void vat_describe(Vat *v, Value x, char *buf, size_t n)
{
    (void)v;
    if (IS_INT(x)) {
        snprintf(buf, n, "\001an integer\002the integer %lld\003",
                 (long long)INT_VAL(x));
        return;
    }
    if (x == V_NIL) {
        snprintf(buf, n, "nil");
        return;
    }
    if (x == V_TRUE || x == V_FALSE) {
        snprintf(buf, n, "%s", x == V_TRUE ? "true" : "false");
        return;
    }
    Obj *o = OBJ(x);
    char text[41];
    switch (obj_type(o)) {
    case T_STRING:
    case T_SYMBOL: {
        size_t len = bytes_len(o), k = 0;
        for (; k < len && k < sizeof text - 1; k++) {
            unsigned char ch = (unsigned char)bytes_ptr(o)[k];
            text[k] = ch < 32 ? '?' : (char)ch;
        }
        text[utf8_whole(text, k)] = 0;
        if (obj_type(o) == T_STRING)
            snprintf(buf, n, "\001a string\002the string '%s'\003", text);
        else
            snprintf(buf, n, "\001a symbol\002the symbol #%s\003", text);
        break;
    }
    case T_BYTES:
        snprintf(buf, n, "\001bytes\002%lu bytes\003",
                 (unsigned long)bytes_len(o));
        break;
    case T_FLOAT:
        snprintf(buf, n, "\001a float\002the float %g\003", float_val(x));
        break;
    case T_LARGE:
        snprintf(buf, n, "\001an integer\002an integer of %lu bits or so\003",
                 (unsigned long)(obj_size(o) - 1) * LIMB_BITS);
        break;
    case T_ARRAY:
        snprintf(buf, n, "\001an array\002an array of %lu\003",
                 (unsigned long)obj_size(o));
        break;
    case T_BLOCK:
        snprintf(buf, n, "a block");
        break;
    case T_FAR:
        snprintf(buf, n, "a far reference");
        break;
    case T_PROMISE:
        snprintf(buf, n, "a promise");
        break;
    case T_VAT:
        snprintf(buf, n, "a vat");
        break;
    case T_CONTEXT:
        snprintf(buf, n, "a context");
        break;
    case T_HALT:
        snprintf(buf, n, "a halted turn");
        break;
    case T_SLOTS:
        snprintf(buf, n, "an object");
        break;
    case T_PORT:
        snprintf(buf, n, "a port");
        break;
    case T_METHOD:
        snprintf(buf, n, "a method");
        break;
    default:
        snprintf(buf, n, "an internal object");
    }
}

/*
 * How a value is shown when nothing better is known about it: a slot object
 * as the names of its slots, anything else as vat_describe puts it. This is
 * `traits object`'s printString, and what the host falls back on when an
 * object's own printString fails.
 */
Value vat_plain_string(Vat *v, Value x)
{
    char buf[512];
    size_t used = 0;
    if (is_type(x, T_SLOTS)) {
        Obj *m = OBJ(OBJ(x)->f[0]);
        int64_t n = MAP_N(m), i;
        used += (size_t)snprintf(buf, sizeof buf, "(|");
        for (i = 0; i < n && used + 80 < sizeof buf; i++) {
            int flags = (int)INT_VAL(MAP_FLAGS(m, i));
            used += (size_t)snprintf(buf + used, sizeof buf - used,
                                     "%s%.60s%s", i ? ". " : " ",
                                     bytes_ptr(OBJ(MAP_NAME(m, i))),
                                     flags & SLOT_PARENT ? "*" : "");
        }
        used += (size_t)snprintf(buf + used, sizeof buf - used, "%s |)",
                                 i < n ? ". ..." : "");
    } else {
        /* Keep the form that shows the value, without the marks. */
        char both[160];
        vat_describe(v, x, both, sizeof both);
        const char *full = strchr(both, 2);
        for (const char *s2 = full ? full + 1 : both; *s2 && *s2 != 3; s2++)
            buf[used++] = *s2;
    }
    return str_new(v, buf, used);
}

/* Take slot `name` out of a slot object. Returns 0 if it has none, and -1
 * with an error if the object is not this vat's to change. */
int obj_remove_slot(Vat *v, Value obj, Value name)
{
    if (is_shared(v, obj))
        return vat_frozen(v);
    Obj *o = OBJ(obj);
    Obj *m = OBJ(o->f[0]);
    int64_t n = MAP_N(m), idx = -1;
    for (int64_t i = 0; i < n; i++)
        if (MAP_NAME(m, i) == name)
            idx = i;
    if (idx < 0)
        return 0;
    v->epoch++; /* the object's shape is about to change */
    PUSH(obj);
    Obj *nm = vat_alloc_values(v, T_MAP, (size_t)(1 + 3 * (n - 1)));
    o = OBJ(ST(0));
    m = OBJ(o->f[0]);
    nm->f[0] = MK_INT(n - 1);
    for (int64_t i = 0, j = 0; i < n; i++) {
        if (i == idx)
            continue;
        MAP_NAME(nm, j) = MAP_NAME(m, i);
        MAP_SETTER(nm, j) = MAP_SETTER(m, i);
        MAP_FLAGS(nm, j) = MAP_FLAGS(m, i);
        o->f[1 + j] = o->f[1 + i];
        j++;
    }
    o->f[n] = V_NIL;
    o->f[0] = VAL(nm);
    POPN(1);
    return 1;
}

/*
 * vat.c - creating a vat, bootstrapping its first objects, and the public API.
 *
 * A vat is one agent's world: a heap, a root object (the lobby) and at most
 * one thread of control. M0 runs a single vat. From M2 an image holds many,
 * and they share nothing mutable.
 */
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>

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
 * names them, and the lobby. Everything else is defined by the prelude.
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
    };
    size_t nkinds = sizeof kinds / sizeof kinds[0];

    Obj *em = vat_alloc_values(v, T_MAP, 1);
    em->f[0] = MK_INT(0);
    v->wk[WK_EMPTY_MAP] = VAL(em);

    for (size_t i = 0; i < nkinds; i++)
        v->wk[kinds[i].wk] = new_slot_object(v, 8);
    v->wk[WK_TRAITS] = new_slot_object(v, 16);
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
    v->wk[WK_SYM_PRINTSTRING] = sym_intern(v, "printString", 11);
}

SkepVat *skep_vat_new(const SkepConfig *cfg, char *err, size_t errlen)
{
    Vat *v = calloc(1, sizeof *v);
    if (!v)
        return NULL;
    size_t size = cfg && cfg->heap_bytes ? cfg->heap_bytes : DEFAULT_HEAP;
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
    if (cfg) {
        v->gc_stress = cfg->gc_stress;
        v->host = cfg->host;
    }
    v->ctx = v->result = v->lobby = v->prim_method = V_NIL;
    for (int i = 0; i < WK_COUNT; i++)
        v->wk[i] = V_NIL;

    bootstrap(v);

    size_t pos = 0;
    for (;;) {
        int r = skep_compile_next(v, skep_prelude, skep_prelude_len, &pos);
        if (r == 0)
            break;
        if (r < 0 || skep_run(v, INT64_MAX) == SKEP_ERROR) {
            if (err)
                snprintf(err, errlen, "prelude: %s\n%s", v->err, v->trace);
            skep_vat_free(v);
            return NULL;
        }
    }
    v->result = V_NIL;
    return v;
}

void skep_vat_free(SkepVat *v)
{
    if (!v)
        return;
    free(v->space);
    free(v->symtab);
    free(v);
}

int skep_compile_next(SkepVat *v, const char *src, size_t len, size_t *pos)
{
    Value method;
    v->err[0] = 0;
    v->trace[0] = 0;
    int r = skep_compile(v, src, len, pos, &method);
    if (r <= 0)
        return r;
    return vat_start(v, method) < 0 ? -1 : 1;
}

const char *skep_result_text(SkepVat *v, size_t *len)
{
    if (!is_type(v->result, T_STRING))
        return NULL;
    Obj *s = OBJ(v->result);
    if (len)
        *len = bytes_len(s);
    return bytes_ptr(s);
}

const char *skep_error(SkepVat *v) { return v->err; }
const char *skep_trace(SkepVat *v) { return v->trace; }

void skep_stats(SkepVat *v, SkepStats *out)
{
    out->gc_count = v->gc_count;
    out->sends = v->send_count;
    out->cache_hits = v->ic_hits;
    out->instructions = v->instr_count;
    out->yields = v->yield_count;
    out->allocated_bytes = v->alloc_bytes;
    out->heap_used = (size_t)(v->top - v->space);
    out->heap_size = v->space_size;
}

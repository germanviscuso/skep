/*
 * load.c - the kernel, compiled before, put into a vat.
 *
 * What tools/kernel.skep writes: every statement of the kernel's text as
 * the parts of a method (parts.c), made by the compiler in Skep. Each is
 * made into a method and run, one after another, as if it had just been
 * compiled here.
 *
 * Code names a primitive by its number, and an instruction is a number. So
 * the file begins with the names of the primitives, in the order they had
 * where it was compiled, and with those of the instructions. The first are
 * translated to the numbers they have here, so that a kernel compiled some
 * time ago can start a VM whose table has changed since; the instructions
 * have to be the same as far as they go.
 *
 * It is text, so that it is the same on every machine and
 * what changed in it can be read. After a first line that says what it is,
 * values follow one another, with spaces and ends of lines between them
 * where the writer liked:
 *
 *   n t f          nil, true, false
 *   i-12           a whole number
 *   d2.5           a float, as C reads one
 *   s5:hello       a string and how long it is; y5:hello a symbol
 *   a3 ...         an array of three, and the three
 *   x2:0a11        an array of small numbers, two hexadecimal digits each
 *
 * It is trusted, and may name primitives: it comes with the program. Its
 * methods are closed to other vats until `_Open:` opens them (parts.c).
 */
#include "vm.h"

#include <stdlib.h>

#define FIRST_LINE "skep kernel 2\n"
#define MOST_INSIDE 200

typedef struct Text {
    const char *p, *end;
} Text;

static int space(char c) { return c == ' ' || c == '\n'; }

static int number(Text *t, int64_t *n)
{
    int negative = t->p < t->end && *t->p == '-';
    const char *from = t->p += negative;
    uint64_t x = 0;
    while (t->p < t->end && *t->p >= '0' && *t->p <= '9' && t->p - from < 19)
        x = x * 10 + (uint64_t)(*t->p++ - '0');
    *n = negative ? -(int64_t)x : (int64_t)x;
    return t->p > from;
}

/* How many bytes or elements follow, which cannot be more than there is
 * text left. */
static int length(Text *t, int64_t *n)
{
    return number(t, n) && *n >= 0 && *n <= t->end - t->p;
}

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* The next value, or 0 if the text is not one. */
static Value value(Vat *v, Text *t, int inside)
{
    while (t->p < t->end && space(*t->p))
        t->p++;
    if (t->p == t->end || inside > MOST_INSIDE)
        return 0;
    int64_t n;
    char tag = *t->p++;
    switch (tag) {
    case 'n':
        return V_NIL;
    case 't':
        return V_TRUE;
    case 'f':
        return V_FALSE;
    case 'i':
        return number(t, &n) ? MK_INT(n) : 0;
    case 'd': {
        char digits[64];
        size_t k = 0;
        while (t->p < t->end && !space(*t->p) && k < sizeof digits - 1)
            digits[k++] = *t->p++;
        digits[k] = 0;
        return k ? float_new(v, strtod(digits, NULL)) : 0;
    }
    case 's':
    case 'y': {
        if (!length(t, &n) || t->p == t->end || *t->p++ != ':' ||
            n > t->end - t->p)
            return 0;
        const char *from = t->p;
        t->p += n;
        return tag == 's' ? str_new(v, from, (size_t)n)
                          : sym_intern(v, from, (size_t)n);
    }
    case 'x': {
        if (!length(t, &n) || t->p == t->end || *t->p++ != ':' ||
            2 * n > t->end - t->p)
            return 0;
        Obj *a = vat_alloc_values(v, T_ARRAY, (size_t)n);
        for (int64_t i = 0; i < n; i++, t->p += 2) {
            int high = hex(t->p[0]), low = hex(t->p[1]);
            if (high < 0 || low < 0)
                return 0;
            a->f[i] = MK_INT(high * 16 + low);
        }
        return VAL(a);
    }
    case 'a': {
        if (!length(t, &n))
            return 0;
        PUSH(VAL(vat_alloc_values(v, T_ARRAY, (size_t)n)));
        for (int64_t i = 0; i < n; i++) {
            Value x = value(v, t, inside + 1);
            if (!x) {
                POPN(1);
                return 0;
            }
            OBJ(ST(0))->f[i] = x;
        }
        Value a = ST(0);
        POPN(1);
        return a;
    }
    }
    return 0;
}

/* The primitives of the VM the kernel was compiled on: for each of their
 * numbers the one it has here, or -1. */
typedef struct Table {
    int n;
    int here[256];
} Table;

static int name_at(Value names, size_t i, char *out, size_t cap)
{
    Value x = OBJ(names)->f[i];
    if (!is_type(x, T_STRING) || bytes_len(OBJ(x)) >= cap)
        return 0;
    memcpy(out, bytes_ptr(OBJ(x)), bytes_len(OBJ(x)));
    out[bytes_len(OBJ(x))] = 0;
    return 1;
}

static int read_table(Vat *v, Text *t, Table *tab)
{
    char name[64];
    Value names = value(v, t, 0);
    if (!names || !is_type(names, T_ARRAY) || obj_size(OBJ(names)) > 256)
        return 0;
    tab->n = (int)obj_size(OBJ(names));
    for (int i = 0; i < tab->n; i++) {
        if (!name_at(names, (size_t)i, name, sizeof name))
            return 0;
        tab->here[i] = -1;
        for (int k = 0; k < skep_nprims; k++)
            if (!strcmp(skep_prims[k].name, name))
                tab->here[i] = k;
    }
    PUSH(names);
    names = value(v, t, 0);
    POPN(1);
    if (!names || !is_type(names, T_ARRAY))
        return 0;
    for (size_t i = 0; i < obj_size(OBJ(names)); i++)
        if (!name_at(names, i, name, sizeof name) ||
            !opcode_name((int)i) || strcmp(opcode_name((int)i), name))
            return 0;
    return 1;
}

/* Put the numbers of this VM's primitives where those of the other are,
 * in the parts of a method and of the methods inside it. Nothing here
 * allocates. */
static int translate(Value parts, const Table *tab, int inside)
{
    if (!is_type(parts, T_ARRAY) || obj_size(OBJ(parts)) < D_SIZE ||
        inside > MOST_INSIDE)
        return 0;
    Obj *d = OBJ(parts);
    if (IS_INT(d->f[D_PRIM])) {
        int64_t p = INT_VAL(d->f[D_PRIM]);
        if (p < 0 || p >= tab->n || tab->here[p] < 0)
            return 0;
        d->f[D_PRIM] = MK_INT(tab->here[p]);
    }
    if (is_type(d->f[D_CODE], T_ARRAY)) {
        Obj *code = OBJ(d->f[D_CODE]);
        size_t n = obj_size(code);
        for (size_t i = 0; i < n;) {
            int op = (int)INT_VAL(code->f[i]), len = opcode_length(op);
            if (!len || i + (size_t)len > n)
                return 0;
            if (op == OP_PRIM) {
                int64_t p = INT_VAL(code->f[i + 1]);
                if (p >= tab->n || tab->here[p] < 0)
                    return 0;
                code->f[i + 1] = MK_INT(tab->here[p]);
            }
            i += (size_t)len;
        }
    }
    if (is_type(d->f[D_LITS], T_ARRAY)) {
        Obj *lits = OBJ(d->f[D_LITS]);
        for (size_t i = 0; i < obj_size(lits); i++) {
            Value x = lits->f[i];
            if (is_type(x, T_ARRAY) && obj_size(OBJ(x)) == 2 &&
                is_type(OBJ(x)->f[1], T_ARRAY) &&
                is_type(OBJ(x)->f[0], T_SYMBOL) &&
                bytes_len(OBJ(OBJ(x)->f[0])) == 6 && /* #method, not #map */
                !translate(OBJ(x)->f[1], tab, inside + 1))
                return 0;
        }
    }
    if (is_type(d->f[D_EXAMPLES], T_ARRAY)) {
        Obj *all = OBJ(d->f[D_EXAMPLES]);
        for (size_t i = 0; i < obj_size(all); i++)
            if (!translate(all->f[i], tab, inside + 1))
                return 0;
    }
    return 1;
}

/* Run every statement in `text`. 0 with the vat's error set if one fails
 * or is none. */
int kernel_load(Vat *v, const char *text, size_t len)
{
    size_t first = sizeof FIRST_LINE - 1;
    Text t = {text + first, text + len};
    if (len < first || memcmp(text, FIRST_LINE, first) != 0) {
        vat_error(v, "this is not a kernel that was compiled for this VM");
        return 0;
    }
    Table tab;
    if (!read_table(v, &t, &tab)) {
        vat_error(v, "the kernel was compiled for a VM with other "
                     "instructions, or is damaged");
        return 0;
    }
    for (;;) {
        while (t.p < t.end && space(*t.p))
            t.p++;
        if (t.p == t.end)
            return 1;
        Value parts = value(v, &t, 0);
        if (parts && !translate(parts, &tab, 0)) {
            vat_error(v, "the compiled kernel uses a primitive this VM does "
                         "not have, or is damaged before byte %ld",
                      (long)(t.p - text));
            return 0;
        }
        if (!parts) {
            vat_error(v, "the compiled kernel is damaged at byte %ld",
                      (long)(t.p - text));
            return 0;
        }
        Value method = method_of_kernel(v, parts);
        int64_t fuel = INT64_MAX;
        v->err[0] = 0;
        v->trace[0] = 0;
        if (!method || vat_start(v, method) < 0 ||
            vat_run(v, &fuel) == SKEP_ERROR)
            return 0;
    }
}

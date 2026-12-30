/*
 * load.c - the kernel, compiled before, put into a vat.
 *
 * What tools/kernel.skep writes: every statement of the kernel's text as
 * the parts of a method (parts.c), made by the compiler in Skep. Each is
 * made into a method and run, one after another, as if it had just been
 * compiled here. It is text, so that it is the same on every machine and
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
 * It is trusted as the VM's own compiler is: it comes with the program.
 */
#include "vm.h"

#include <stdlib.h>

#define FIRST_LINE "skep kernel 1\n"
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
    for (;;) {
        while (t.p < t.end && space(*t.p))
            t.p++;
        if (t.p == t.end)
            return 1;
        Value parts = value(v, &t, 0);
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

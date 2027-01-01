/*
 * prims.c - primitives: the operations Skep code cannot express in itself.
 *
 * Skep code reaches a primitive by sending a message whose name starts with
 * an underscore (`_NumAdd: n`). The compiler turns that into OP_PRIM. The
 * kernel wraps each primitive in an ordinary method, so user code never
 * needs the underscore names.
 *
 * A primitive finds its receiver and arguments in the calling context
 * through P_RECV and P_ARG. Those macros re-read the context every time, so
 * they stay correct across an allocation; a C local holding a Value does not.
 * A primitive never calls back into the interpreter.
 */
#include "vm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define P_RECV (OBJ(v->ctx)->f[v->pbase])
#define P_ARG(i) (OBJ(v->ctx)->f[v->pbase + 1 + (i)])

static int fail(Vat *v, const char *msg)
{
    /* What a primitive refuses is an argument, unless it says otherwise. */
    vat_error(v, *msg == '\004' ? "%s" : KIND("argument") "%s", msg);
    return PRIM_FAIL;
}

/* ---------------------------------------------------------------- numbers */

static int to_double(Value x, double *out)
{
    if (IS_INT(x)) {
        *out = (double)INT_VAL(x);
        return 1;
    }
    if (is_type(x, T_FLOAT)) {
        *out = float_val(x);
        return 1;
    }
    return 0;
}

static int mul_overflows(int64_t a, int64_t b)
{
    if (a == 0 || b == 0)
        return 0;
    int64_t lim = SMALLINT_MAX;
    int64_t aa = a < 0 ? -a : a, bb = b < 0 ? -b : b;
    return aa > lim / bb;
}

/*
 * Integers have no end. Those of 63 bits are worked with here. What is
 * asked of a larger one, or comes to one, is asked again as another
 * message (`largeAdd:` and so on), which kernel/large.skep answers: all
 * that is known of large ones here is how they are kept (T_LARGE), and
 * that one is beyond every small one.
 */
static int is_number(Value x)
{
    return IS_INT(x) || is_type(x, T_FLOAT) || is_type(x, T_LARGE);
}

static int is_integer(Value x) { return IS_INT(x) || is_type(x, T_LARGE); }

static int one_is_large(Value a, Value b)
{
    return (is_type(a, T_LARGE) && is_number(b)) ||
           (is_type(b, T_LARGE) && is_number(a));
}

static int num_arith(Vat *v, Value *res, int op)
{
    Value a = P_RECV, b = P_ARG(0);
    const char *large = op == '+'   ? "largeAdd:"
                        : op == '-' ? "largeSubtract:"
                        : op == '*' ? "largeMultiply:"
                                    : "largeDivide:";
    if (IS_INT(a) && IS_INT(b)) {
        int64_t x = INT_VAL(a), y = INT_VAL(b), r;
        switch (op) {
        case '+':
            r = x + y;
            break;
        case '-':
            r = x - y;
            break;
        case '*':
            if (mul_overflows(x, y))
                return vat_instead(v, large, 1);
            r = x * y;
            break;
        default:
            if (y == 0)
                return fail(v, KIND("arithmetic") "division by zero");
            if (x % y != 0) {
                const int64_t exact = (int64_t)1 << 53;
                if (x > exact || x < -exact || y > exact || y < -exact)
                    return vat_instead(v, large, 1); /* no float is x or y */
                goto floats;
            }
            r = x / y;
        }
        if (r > SMALLINT_MAX || r < SMALLINT_MIN)
            return vat_instead(v, large, 1);
        *res = MK_INT(r);
        return PRIM_OK;
    }
    if (one_is_large(a, b))
        return vat_instead(v, large, 1);
floats:;
    double x, y, r;
    if (!to_double(a, &x) || !to_double(b, &y))
        return fail(v, "arithmetic needs two numbers");
    switch (op) {
    case '+':
        r = x + y;
        break;
    case '-':
        r = x - y;
        break;
    case '*':
        r = x * y;
        break;
    default:
        if (y == 0)
            return fail(v, KIND("arithmetic") "division by zero");
        r = x / y;
    }
    *res = float_new(v, r);
    return PRIM_OK;
}

static int prim_num_add(Vat *v, Value *res) { return num_arith(v, res, '+'); }
static int prim_num_sub(Vat *v, Value *res) { return num_arith(v, res, '-'); }
static int prim_num_mul(Vat *v, Value *res) { return num_arith(v, res, '*'); }
static int prim_num_div(Vat *v, Value *res) { return num_arith(v, res, '/'); }

static int num_compare(Vat *v, Value *res, int op)
{
    Value a = P_RECV, b = P_ARG(0);
    if (IS_INT(a) && IS_INT(b)) {
        int64_t x = INT_VAL(a), y = INT_VAL(b);
        *res = MK_BOOL(op == '<'   ? x < y
                       : op == '>' ? x > y
                       : op == 'l' ? x <= y
                       : op == 'g' ? x >= y
                                   : x == y);
        return PRIM_OK;
    }
    if (one_is_large(a, b)) {
        if (IS_INT(a) || IS_INT(b)) {
            /* Beyond every small one, on the side its sign says. */
            int less = IS_INT(b) ? OBJ(a)->f[0] == V_TRUE
                                 : OBJ(b)->f[0] == V_FALSE;
            *res = MK_BOOL(op != '=' && less == (op == '<' || op == 'l'));
            return PRIM_OK;
        }
        return vat_instead(v,
                           op == '<'   ? "largeLess:"
                           : op == '>' ? "largeMore:"
                           : op == 'l' ? "largeAtMost:"
                           : op == 'g' ? "largeAtLeast:"
                                       : "largeEqual:",
                           1);
    }
    double x, y;
    if (!to_double(a, &x) || !to_double(b, &y)) {
        if (op == '=') {
            *res = V_FALSE;
            return PRIM_OK;
        }
        return fail(v, "comparison needs two numbers");
    }
    *res = MK_BOOL(op == '<'   ? x < y
                   : op == '>' ? x > y
                   : op == 'l' ? x <= y
                   : op == 'g' ? x >= y
                               : x == y);
    return PRIM_OK;
}

static int prim_num_lt(Vat *v, Value *res) { return num_compare(v, res, '<'); }
static int prim_num_le(Vat *v, Value *res) { return num_compare(v, res, 'l'); }
static int prim_num_gt(Vat *v, Value *res) { return num_compare(v, res, '>'); }
static int prim_num_ge(Vat *v, Value *res) { return num_compare(v, res, 'g'); }
static int prim_num_eq(Vat *v, Value *res) { return num_compare(v, res, '='); }

/* What a method answers that is one constant and nothing else, like
 * `isNil = ( false )`: it is taken for a method that only passes itself to
 * one of these, and is run without a context (`wrapped:` in
 * kernel/compiler.skep, and parts.c). */
static int prim_self(Vat *v, Value *res) { *res = P_RECV; return PRIM_OK; }
static int prim_nil(Vat *v, Value *res) { (void)v; *res = V_NIL; return PRIM_OK; }
static int prim_true(Vat *v, Value *res) { (void)v; *res = V_TRUE; return PRIM_OK; }
static int prim_false(Vat *v, Value *res) { (void)v; *res = V_FALSE; return PRIM_OK; }

/* Integer division and remainder, rounding toward negative infinity. */
static int int_divmod(Vat *v, Value *res, int want_mod)
{
    Value a = P_RECV, b = P_ARG(0);
    const char *large = want_mod ? "largeRemainder:" : "largeQuotient:";
    if (!is_integer(a) || !is_integer(b))
        return fail(v, "integer division needs two integers");
    if (!IS_INT(a) || !IS_INT(b))
        return vat_instead(v, large, 1);
    int64_t x = INT_VAL(a), y = INT_VAL(b);
    if (y == 0)
        return fail(v, KIND("arithmetic") "division by zero");
    int64_t q = x / y, r = x % y;
    if (r != 0 && ((r < 0) != (y < 0))) {
        q -= 1;
        r += y;
    }
    if (!want_mod && q > SMALLINT_MAX) /* the least one by -1 */
        return vat_instead(v, large, 1);
    *res = MK_INT(want_mod ? r : q);
    return PRIM_OK;
}

static int prim_int_div(Vat *v, Value *res) { return int_divmod(v, res, 0); }
static int prim_int_mod(Vat *v, Value *res) { return int_divmod(v, res, 1); }

/* Bit by bit, a negative number being what it is in two's complement with
 * its sign going on for ever. */
static int int_bits(Vat *v, Value *res, int op)
{
    Value a = P_RECV, b = P_ARG(0);
    if (!is_integer(a) || !is_integer(b))
        return fail(v, "bits are asked of two integers");
    if (!IS_INT(a) || !IS_INT(b))
        return vat_instead(v,
                           op == '&'   ? "largeAnd:"
                           : op == '|' ? "largeOr:"
                                       : "largeXor:",
                           1);
    int64_t x = INT_VAL(a), y = INT_VAL(b);
    *res = MK_INT(op == '&' ? (x & y) : op == '|' ? (x | y) : (x ^ y));
    return PRIM_OK;
}

static int prim_bit_and(Vat *v, Value *res) { return int_bits(v, res, '&'); }
static int prim_bit_or(Vat *v, Value *res) { return int_bits(v, res, '|'); }
static int prim_bit_xor(Vat *v, Value *res) { return int_bits(v, res, '^'); }

/* `_BitShift: n`: to the left by n, or to the right by -n, rounding down. */
static int prim_bit_shift(Vat *v, Value *res)
{
    if (!is_integer(P_RECV) || !is_integer(P_ARG(0)))
        return fail(v, "bits are shifted by an integer");
    if (IS_INT(P_RECV) && IS_INT(P_ARG(0))) {
        int64_t x = INT_VAL(P_RECV), n = INT_VAL(P_ARG(0));
        if (n <= 0) {
            *res = MK_INT(n <= -63 ? (x < 0 ? -1 : 0) : x >> -n);
            return PRIM_OK;
        }
        if (x == 0 || (n < 62 && x <= SMALLINT_MAX >> n &&
                       x >= -(SMALLINT_MAX >> n))) {
            *res = MK_INT(x * ((int64_t)1 << (x ? n : 0)));
            return PRIM_OK;
        }
    }
    return vat_instead(v, "largeShift:", 1);
}

/* `anInteger _IntLimbs`: its size without its sign, as an array of parts
 * of LIMB_BITS bits, the least first; none for 0. */
static int prim_int_limbs(Vat *v, Value *res)
{
    Value x = P_RECV;
    if (!is_integer(x))
        return fail(v, "not an integer");
    if (!IS_INT(x)) {
        size_t n = obj_size(OBJ(x)) - 1;
        Obj *a = vat_alloc_values(v, T_ARRAY, n);
        for (size_t i = 0; i < n; i++)
            a->f[i] = OBJ(P_RECV)->f[1 + i];
        *res = VAL(a);
        return PRIM_OK;
    }
    uint64_t m = INT_VAL(x) < 0 ? (uint64_t)-INT_VAL(x) : (uint64_t)INT_VAL(x);
    size_t n = 0;
    for (uint64_t left = m; left; left >>= LIMB_BITS)
        n++;
    Obj *a = vat_alloc_values(v, T_ARRAY, n);
    for (size_t i = 0; i < n; i++, m >>= LIMB_BITS)
        a->f[i] = MK_INT(m & (((uint64_t)1 << LIMB_BITS) - 1));
    *res = VAL(a);
    return PRIM_OK;
}

/* `anArray _LimbsAsInteger: isBelowZero`: the other way. Zeros at the end
 * count for nothing, and what fits a small integer is one. */
static int prim_limbs_as_int(Vat *v, Value *res)
{
    Value minus = P_ARG(0);
    if (!is_type(P_RECV, T_ARRAY) || (minus != V_TRUE && minus != V_FALSE))
        return fail(v, "the parts of an integer are an array");
    Obj *a = OBJ(P_RECV);
    size_t n = obj_size(a);
    for (size_t i = 0; i < n; i++)
        if (!IS_INT(a->f[i]) || INT_VAL(a->f[i]) < 0 ||
            INT_VAL(a->f[i]) >> LIMB_BITS)
            return fail(v, "a part of an integer has 30 bits");
    while (n && a->f[n - 1] == MK_INT(0))
        n--;
    if (n < 3 || (n == 3 && INT_VAL(a->f[2]) < 4) ||
        /* the least small one, which has no twin above zero */
        (n == 3 && minus == V_TRUE && a->f[2] == MK_INT(4) &&
         a->f[1] == MK_INT(0) && a->f[0] == MK_INT(0))) {
        int64_t m = 0;
        while (n)
            m = m * ((int64_t)1 << LIMB_BITS) + INT_VAL(a->f[--n]);
        *res = MK_INT(minus == V_TRUE ? -m : m);
        return PRIM_OK;
    }
    Obj *o = vat_alloc_values(v, T_LARGE, 1 + n);
    o->f[0] = P_ARG(0);
    for (size_t i = 0; i < n; i++)
        o->f[1 + i] = OBJ(P_RECV)->f[i];
    *res = VAL(o);
    return PRIM_OK;
}

static int prim_int_print_string(Vat *v, Value *res)
{
    char buf[32];
    if (!IS_INT(P_RECV))
        return fail(v, "not an integer");
    int n = snprintf(buf, sizeof buf, "%lld", (long long)INT_VAL(P_RECV));
    *res = str_new(v, buf, (size_t)n);
    return PRIM_OK;
}

/* `_IntAsCharacter`: the string of one byte whose code the integer is.
 * It is what `codeAt:` undoes, and what lets Skep code make a string of
 * bytes it has worked out (a JSON escape, a UTF-8 sequence). */
static int prim_int_as_character(Vat *v, Value *res)
{
    long long c = IS_INT(P_RECV) ? (long long)INT_VAL(P_RECV) : -1;
    if (c < 0 || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
        return fail(v, "no character has that number");
    char b[4];
    size_t n = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    if (n == 1)
        b[0] = (char)c;
    else
        for (size_t i = n; i > 0; i--, c >>= 6)
            b[i - 1] = (char)(i > 1 ? 0x80 | (c & 0x3F)
                                    : ((0xF00 >> n) & 0xFF) | c);
    *res = str_new(v, b, n);
    return PRIM_OK;
}

static int prim_int_as_byte(Vat *v, Value *res)
{
    if (!IS_INT(P_RECV) || INT_VAL(P_RECV) < 0 || INT_VAL(P_RECV) > 255)
        return fail(v, "a byte is an integer from 0 to 255");
    char byte = (char)(unsigned char)INT_VAL(P_RECV);
    *res = bytes_new(v, &byte, 1);
    return PRIM_OK;
}

static int prim_int_as_float(Vat *v, Value *res)
{
    if (!IS_INT(P_RECV))
        return fail(v, "not an integer");
    *res = float_new(v, (double)INT_VAL(P_RECV));
    return PRIM_OK;
}

static int prim_float_print_string(Vat *v, Value *res)
{
    char buf[40];
    if (!is_type(P_RECV, T_FLOAT))
        return fail(v, "not a float");
    double d = float_val(P_RECV);
    int n = 0;
    /* The shortest decimal text that reads back as the same double. */
    for (int digits = 15; digits <= 17; digits++) {
        n = snprintf(buf, sizeof buf, "%.*g", digits, d);
        if (strtod(buf, NULL) == d)
            break;
    }
    if (!strpbrk(buf, ".einf") && n + 2 < (int)sizeof buf) {
        buf[n++] = '.';
        buf[n++] = '0';
        buf[n] = 0;
    }
    *res = str_new(v, buf, (size_t)n);
    return PRIM_OK;
}

static int prim_float_truncated(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_FLOAT))
        return fail(v, "not a float");
    double d = trunc(float_val(P_RECV));
    if (!(d >= -4.0e18 && d <= 4.0e18))
        return vat_instead(v, "largeTruncated", 0);
    *res = MK_INT((int64_t)d);
    return PRIM_OK;
}

static int prim_float_sqrt(Vat *v, Value *res)
{
    double d;
    if (!to_double(P_RECV, &d))
        return fail(v, "not a number");
    if (d < 0)
        return fail(v, KIND("arithmetic") "square root of a negative number");
    *res = float_new(v, sqrt(d));
    return PRIM_OK;
}

/* ---------------------------------------------------------------- strings */

/* A number that is the same for strings of the same bytes, whatever vat
 * they are in and whenever it is asked: for tables that find a key by
 * it. Thirty bits, so that arithmetic on it does not overflow. A symbol
 * and a string of the same letters have the same one. */
static int prim_str_hash(Vat *v, Value *res)
{
    if (!is_str(P_RECV) && !is_type(P_RECV, T_SYMBOL))
        return fail(v, "not a string");
    Obj *o = OBJ(P_RECV);
    uint64_t h = 1469598103934665603ull;
    const unsigned char *b = (const unsigned char *)bytes_ptr(o);
    size_t n = bytes_len(o);
    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    *res = MK_INT((int64_t)((h ^ (h >> 31)) & 0x3fffffff));
    return PRIM_OK;
}

static int prim_str_size(Vat *v, Value *res)
{
    if (is_str(P_RECV))
        *res = MK_INT((int64_t)str_places(OBJ(P_RECV)));
    else if (is_type(P_RECV, T_SYMBOL))
        *res = MK_INT((int64_t)utf8_count(bytes_ptr(OBJ(P_RECV)),
                                          bytes_len(OBJ(P_RECV))));
    else
        return fail(v, "not a string");
    return PRIM_OK;
}

/* Two texts are a text. Bytes with anything are bytes. */
static int prim_str_concat(Vat *v, Value *res)
{
    if (!is_str(P_RECV) || !is_str(P_ARG(0)))
        return fail(v, "',' needs two strings");
    size_t la = bytes_len(OBJ(P_RECV)), lb = bytes_len(OBJ(P_ARG(0)));
    int text = is_type(P_RECV, T_STRING) && is_type(P_ARG(0), T_STRING);
    Obj *o = text ? str_alloc(v, la + lb, str_places(OBJ(P_RECV)) +
                                              str_places(OBJ(P_ARG(0))))
                  : bytes_alloc(v, T_BYTES, la + lb);
    memcpy(bytes_ptr(o), bytes_ptr(OBJ(P_RECV)), la);
    memcpy(bytes_ptr(o) + la, bytes_ptr(OBJ(P_ARG(0))), lb);
    if (text)
        str_filled(o);
    *res = VAL(o);
    return PRIM_OK;
}

static int prim_str_eq(Vat *v, Value *res)
{
    Value a = P_RECV, b = P_ARG(0);
    if (!is_str(a) || !is_str(b)) {
        *res = V_FALSE;
        return PRIM_OK;
    }
    size_t la = bytes_len(OBJ(a));
    *res = MK_BOOL(la == bytes_len(OBJ(b)) &&
                   memcmp(bytes_ptr(OBJ(a)), bytes_ptr(OBJ(b)), la) == 0);
    return PRIM_OK;
}

static char *copy_out(Vat *v, Value x, size_t *len);

/* The places from `a` up to but not with `b`, counted from 0, as a string of
 * the same kind. */
static Value str_slice(Vat *v, size_t a, size_t b)
{
    size_t from = str_place(OBJ(P_RECV), a), to = str_place(OBJ(P_RECV), b);
    Obj *o = is_type(P_RECV, T_STRING) ? str_alloc(v, to - from, b - a)
                                       : bytes_alloc(v, T_BYTES, to - from);
    memcpy(bytes_ptr(o), bytes_ptr(OBJ(P_RECV)) + from, to - from);
    if (is_type(P_RECV, T_STRING))
        str_filled(o);
    return VAL(o);
}

/*
 * There is no character type. `at:` answers the string of one character (or
 * one byte) at a place, and `codeAt:` its number.
 */
static int str_index(Vat *v, int64_t *i)
{
    if (!is_str(P_RECV) || !IS_INT(P_ARG(0)))
        return fail(v, "a string is indexed with an integer");
    *i = INT_VAL(P_ARG(0));
    if (*i < 1 || (uint64_t)*i > str_places(OBJ(P_RECV)))
        return fail(v, KIND("bounds") "string index out of bounds");
    return PRIM_OK;
}

static int prim_str_at(Vat *v, Value *res)
{
    int64_t i;
    if (str_index(v, &i) != PRIM_OK)
        return PRIM_FAIL;
    *res = str_slice(v, (size_t)i - 1, (size_t)i);
    return PRIM_OK;
}

/*
 * The first place from `start` on whose character is not in `aSet`, one
 * past the end if there is none. A set is an array that has true at the
 * places of the characters in it, 0 being the first; its last place goes
 * for every character that has no place of its own.
 */
static int prim_str_past(Vat *v, Value *res)
{
    if (!is_str(P_RECV))
        return fail(v, "not a string");
    if (!is_type(P_ARG(0), T_ARRAY) || obj_size(OBJ(P_ARG(0))) == 0)
        return fail(v, "a set of characters is an array");
    Obj *s = OBJ(P_RECV);
    const char *b = bytes_ptr(s);
    const Value *in = OBJ(P_ARG(0))->f;
    size_t last = obj_size(OBJ(P_ARG(0))) - 1, c;
    int64_t n = (int64_t)str_places(s);
    if (!IS_INT(P_ARG(1)) || INT_VAL(P_ARG(1)) < 1 ||
        INT_VAL(P_ARG(1)) > n + 1)
        return fail(v, KIND("bounds") "a place in a string is from 1 to one past its end");
    int64_t i = INT_VAL(P_ARG(1)) - 1;
    if (bytes_len(s) == (size_t)n) {
        while (i < n && (c = (unsigned char)b[i],
                         in[c < last ? c : last] == V_TRUE))
            i++;
    } else {
        size_t at = str_place(s, (size_t)i), size;
        for (; i < n; i++, at += size) {
            c = (size_t)utf8_code(b + at, &size);
            if (in[c < last ? c : last] != V_TRUE)
                break;
        }
    }
    *res = MK_INT(i + 1);
    return PRIM_OK;
}

static int prim_str_code_at(Vat *v, Value *res)
{
    int64_t i;
    if (str_index(v, &i) != PRIM_OK)
        return PRIM_FAIL;
    Obj *o = OBJ(P_RECV);
    size_t n;
    if (bytes_len(o) == str_places(o))
        *res = MK_INT((unsigned char)bytes_ptr(o)[i - 1]);
    else
        *res = MK_INT(utf8_code(bytes_ptr(o) + str_place(o, (size_t)i - 1), &n));
    return PRIM_OK;
}

static int prim_str_from_to(Vat *v, Value *res)
{
    if (!is_str(P_RECV) || !IS_INT(P_ARG(0)) || !IS_INT(P_ARG(1)))
        return fail(v, "copyFrom:to: needs a string and two integers");
    int64_t a = INT_VAL(P_ARG(0)), b = INT_VAL(P_ARG(1));
    if (a < 1 || b > (int64_t)str_places(OBJ(P_RECV)) || a > b + 1)
        return fail(v, KIND("bounds") "string range out of bounds");
    *res = str_slice(v, (size_t)a - 1, (size_t)b);
    return PRIM_OK;
}

/* A text as the bytes it is written in, and bytes as the text they are. */
static int prim_str_as(Vat *v, Value *res, int type)
{
    if (!is_str(P_RECV))
        return fail(v, "not a string");
    *res = P_RECV;
    if (is_type(P_RECV, type))
        return PRIM_OK;
    if (type == T_BYTES) {
        size_t n = bytes_len(OBJ(P_RECV));
        Obj *o = bytes_alloc(v, T_BYTES, n);
        memcpy(bytes_ptr(o), bytes_ptr(OBJ(P_RECV)), n);
        *res = VAL(o);
        return PRIM_OK;
    }
    size_t len;
    char *tmp = copy_out(v, P_RECV, &len);
    *res = str_new(v, tmp, len);
    free(tmp);
    return PRIM_OK;
}

static int prim_str_as_text(Vat *v, Value *res)
{
    return prim_str_as(v, res, T_STRING);
}

static int prim_str_as_bytes(Vat *v, Value *res)
{
    return prim_str_as(v, res, T_BYTES);
}

/* Copy a heap string out so that it can be passed to an allocator. */
static char *copy_out(Vat *v, Value s, size_t *len)
{
    (void)v;
    *len = bytes_len(OBJ(s));
    char *tmp = malloc(*len + 1);
    if (!tmp)
        vat_fatal("out of memory");
    memcpy(tmp, bytes_ptr(OBJ(s)), *len + 1);
    return tmp;
}

static int prim_str_as_symbol(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_STRING))
        return fail(v, "not a string");
    size_t len;
    char *tmp = copy_out(v, P_RECV, &len);
    *res = sym_intern(v, tmp, len);
    free(tmp);
    return PRIM_OK;
}

/*
 * `_StrAsFloat`: the float a string spells, or nil. What it takes is what
 * the compiler takes for a number: digits, a fraction, an exponent, and a
 * minus sign before them, with nothing else around. Rounding a decimal to
 * the nearest double takes more than 64 bits of arithmetic in general,
 * which Skep code does not have, so the C library does it.
 */
static int prim_str_as_float(Vat *v, Value *res)
{
    if (!is_str(P_RECV))
        return fail(v, "not a string");
    char buf[64];
    size_t n = bytes_len(OBJ(P_RECV)), i = 0, digits = 0;
    const char *s = bytes_ptr(OBJ(P_RECV));
    *res = V_NIL;
    if (n == 0 || n >= sizeof buf)
        return PRIM_OK;
    if (s[i] == '-')
        i++;
    for (; i < n && s[i] >= '0' && s[i] <= '9'; i++)
        digits++;
    if (digits == 0)
        return PRIM_OK;
    if (i < n && s[i] == '.') {
        digits = 0;
        for (i++; i < n && s[i] >= '0' && s[i] <= '9'; i++)
            digits++;
        if (digits == 0)
            return PRIM_OK;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        size_t from;
        i++;
        if (i < n && (s[i] == '-' || s[i] == '+'))
            i++;
        for (from = i; i < n && s[i] >= '0' && s[i] <= '9'; i++)
            ;
        if (i == from)
            return PRIM_OK;
    }
    if (i != n)
        return PRIM_OK;
    memcpy(buf, s, n);
    buf[n] = 0;
    *res = float_new(v, strtod(buf, NULL));
    return PRIM_OK;
}

static int prim_sym_as_string(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_SYMBOL))
        return fail(v, "not a symbol");
    size_t len;
    char *tmp = copy_out(v, P_RECV, &len);
    *res = str_new(v, tmp, len);
    free(tmp);
    return PRIM_OK;
}

static int prim_str_print(Vat *v, Value *res)
{
    if (!is_str(P_RECV))
        return fail(v, "only a string can be printed directly");
    Obj *s = OBJ(P_RECV);
    if (v->host.write) {
        vat_says(v);
        v->host.write(v->host.ud, bytes_ptr(s), bytes_len(s));
        vat_said(v);
    }
    *res = P_RECV;
    return PRIM_OK;
}

/* `_Output` and `_Output:`: where this vat's printing goes, read and
 * set. Nil is the host. Printing itself is Skep code (`show` in
 * kernel/string.skep), which asks here and sends the object nextPutAll:. */
static int prim_output(Vat *v, Value *res)
{
    *res = v->wk[WK_OUTPUT];
    return PRIM_OK;
}

static int prim_output_set(Vat *v, Value *res)
{
    v->wk[WK_OUTPUT] = P_ARG(0);
    *res = P_ARG(0);
    return PRIM_OK;
}

/* ----------------------------------------------------------------- arrays */

/* May an array of n elements be made? */
static int array_room(Vat *v, Value n)
{
    if (!IS_INT(n) || INT_VAL(n) < 0 || INT_VAL(n) > 100000000)
        return fail(v, "array size must be a non-negative integer");
    if (v->memory_limit && (uint64_t)INT_VAL(n) * 4 > v->memory_limit)
        return fail(v, KIND("limit") "an array of that size is more than this vat may hold");
    return PRIM_OK;
}

static int prim_array_new(Vat *v, Value *res)
{
    if (array_room(v, P_ARG(0)) != PRIM_OK)
        return PRIM_FAIL;
    *res = VAL(vat_alloc_values(v, T_ARRAY, (size_t)INT_VAL(P_ARG(0))));
    return PRIM_OK;
}

static int prim_array_size(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_ARRAY))
        return fail(v, "not an array");
    *res = MK_INT((int64_t)obj_size(OBJ(P_RECV)));
    return PRIM_OK;
}

static int array_index(Vat *v, int64_t *out)
{
    if (!is_type(P_RECV, T_ARRAY) || !IS_INT(P_ARG(0)))
        return fail(v, "array access needs an integer index");
    int64_t i = INT_VAL(P_ARG(0));
    if (i < 1 || (uint64_t)i > obj_size(OBJ(P_RECV)))
        return fail(v, KIND("bounds") "array index out of bounds");
    *out = i - 1;
    return PRIM_OK;
}

static int prim_array_at(Vat *v, Value *res)
{
    int64_t i;
    if (array_index(v, &i) != PRIM_OK)
        return PRIM_FAIL;
    *res = OBJ(P_RECV)->f[i];
    return PRIM_OK;
}

/* `anArray _ArrayFrom: start Size: n`: n of its elements from start on,
 * with nil for those that are past its end: a part of it, or it with room
 * for more. */
static int prim_array_from_size(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_ARRAY))
        return fail(v, "not an array");
    if (!IS_INT(P_ARG(0)) || INT_VAL(P_ARG(0)) < 1)
        return fail(v, KIND("bounds") "a part of an array starts at 1 or after");
    if (array_room(v, P_ARG(1)) != PRIM_OK)
        return PRIM_FAIL;
    size_t from = (size_t)INT_VAL(P_ARG(0)) - 1, n = (size_t)INT_VAL(P_ARG(1));
    Obj *part = vat_alloc_values(v, T_ARRAY, n);
    Obj *a = OBJ(P_RECV);
    size_t has = obj_size(a);
    if (from < has)
        memcpy(part->f, a->f + from,
               (n < has - from ? n : has - from) * sizeof(Value));
    *res = VAL(part);
    return PRIM_OK;
}

static int prim_array_at_put(Vat *v, Value *res)
{
    int64_t i;
    if (array_index(v, &i) != PRIM_OK)
        return PRIM_FAIL;
    if (is_shared(v, P_RECV)) {
        vat_frozen(v);
        return PRIM_FAIL;
    }
    OBJ(P_RECV)->f[i] = P_ARG(1);
    *res = P_ARG(1);
    return PRIM_OK;
}

/* ---------------------------------------------------------------- objects */

static int prim_clone(Vat *v, Value *res)
{
    Value r = P_RECV;
    if (is_type(r, T_SLOTS)) {
        size_t n = (size_t)MAP_N(OBJ(OBJ(r)->f[0]));
        Obj *o = vat_alloc(v, T_SLOTS, 1 + n);
        memcpy(o->f, OBJ(P_RECV)->f, (1 + n) * sizeof(Value));
        *res = VAL(o);
    } else if (is_type(r, T_ARRAY)) {
        size_t n = obj_size(OBJ(r));
        Obj *o = vat_alloc(v, T_ARRAY, n);
        memcpy(o->f, OBJ(P_RECV)->f, n * sizeof(Value));
        *res = VAL(o);
    } else {
        *res = r; /* immutable values are their own clones */
    }
    return PRIM_OK;
}

static int prim_eq(Vat *v, Value *res)
{
    *res = MK_BOOL(P_RECV == P_ARG(0));
    return PRIM_OK;
}

static int prim_add_slots(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_SLOTS))
        return fail(v, "slots can only be added to a slot object");
    if (!is_type(P_ARG(0), T_SLOTS))
        return fail(v, "_AddSlots: needs an object literal");
    int64_t n = MAP_N(OBJ(OBJ(P_ARG(0))->f[0]));
    for (int64_t i = 0; i < n; i++) {
        Obj *src = OBJ(P_ARG(0));
        Obj *m = OBJ(src->f[0]);
        if (!obj_set_slot(v, P_RECV, MAP_NAME(m, i),
                          (int)INT_VAL(MAP_FLAGS(m, i)), src->f[1 + i]))
            return PRIM_FAIL;
    }
    *res = P_RECV;
    return PRIM_OK;
}

static int prim_slot_names(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_SLOTS))
        return fail(v, "not a slot object");
    size_t n = (size_t)MAP_N(OBJ(OBJ(P_RECV)->f[0]));
    Obj *a = vat_alloc_values(v, T_ARRAY, n);
    Obj *m = OBJ(OBJ(P_RECV)->f[0]);
    for (size_t i = 0; i < n; i++)
        a->f[i] = MAP_NAME(m, i);
    *res = VAL(a);
    return PRIM_OK;
}

static int prim_obj_print_string(Vat *v, Value *res)
{
    *res = vat_plain_string(v, P_RECV);
    return PRIM_OK;
}

/*
 * `error:` raises an error with a message of the program's own making. The
 * message may be built from the values the program holds, so the error's
 * summary, which can be sent to a model, does not include it.
 * `_ErrorShown:` is for the kernel's own messages, which name only
 * selectors and source code, and are kept in the summary.
 */
static int raise(Vat *v, int shown)
{
    char text[401];
    size_t n = 0;
    if (is_str(P_ARG(0))) {
        const char *s = bytes_ptr(OBJ(P_ARG(0)));
        size_t len = bytes_len(OBJ(P_ARG(0)));
        for (; n < len && n < sizeof text - 1; n++)
            text[n] = s[n] >= 1 && s[n] <= 5 ? '?' : s[n];
    }
    text[utf8_whole(text, n)] = 0;
    if (!is_str(P_ARG(0)))
        vat_error(v, "error");
    else if (shown)
        vat_error(v, "%s", text);
    else
        vat_error(v, "\001an error raised with error:, whose message is "
                     "not shown\002%s\003", text);
    return PRIM_FAIL;
}

/* `_Error: aText Kind: aSymbol`: the same, of a kind the program names. */
static int prim_error_kind(Vat *v, Value *res)
{
    (void)res;
    if (!is_type(P_ARG(1), T_SYMBOL) || bytes_len(OBJ(P_ARG(1))) == 0 ||
        bytes_len(OBJ(P_ARG(1))) >= sizeof v->err_kind)
        return fail(v, "the kind of an error is a symbol of at most 31 "
                       "characters");
    raise(v, 0);
    memcpy(v->err_kind, bytes_ptr(OBJ(P_ARG(1))), bytes_len(OBJ(P_ARG(1))));
    v->err_kind[bytes_len(OBJ(P_ARG(1)))] = 0;
    return PRIM_FAIL;
}

static int prim_error(Vat *v, Value *res)
{
    (void)res;
    return raise(v, 0);
}

static int prim_error_shown(Vat *v, Value *res)
{
    (void)res;
    return raise(v, 1);
}

static int prim_restart(Vat *v, Value *res)
{
    (void)v;
    (void)res;
    return PRIM_RESTART;
}

/* ------------------------------------------------------------ reflection */

/*
 * These let the kernel's mirrors look at an object's structure without
 * sending it messages. _SlotAt: hands back whatever is in a slot, a method
 * included, without running it.
 */

static Value intern(Vat *v, const char *s) { return sym_intern(v, s, strlen(s)); }

static int prim_kind(Vat *v, Value *res)
{
    Value x = P_RECV;
    const char *k = "internal";
    if (IS_INT(x))
        k = "integer";
    else if (x == V_NIL)
        k = "nil";
    else if (x == V_TRUE || x == V_FALSE)
        k = "boolean";
    else
        switch (obj_type(OBJ(x))) {
        case T_SLOTS: k = "object"; break;
        case T_FLOAT: k = "float"; break;
        case T_LARGE: k = "integer"; break;
        case T_STRING: k = "string"; break;
        case T_BYTES: k = "bytes"; break;
        case T_SYMBOL: k = "symbol"; break;
        case T_ARRAY: k = "array"; break;
        case T_BLOCK: k = "block"; break;
        case T_METHOD: k = "method"; break;
        case T_PORT: k = "port"; break;
        case T_FAR: k = "far"; break;
        case T_PROMISE: k = "promise"; break;
        case T_VAT: k = "vat"; break;
        case T_CONTEXT: k = "context"; break;
        case T_HALT: k = "halt"; break;
        default: break;
        }
    *res = intern(v, k);
    return PRIM_OK;
}

/* Index of slot `name` in a slot object, or -1. */
static int64_t slot_index(Value obj, Value name)
{
    if (!is_type(obj, T_SLOTS))
        return -1;
    Obj *m = OBJ(OBJ(obj)->f[0]);
    for (int64_t i = 0; i < MAP_N(m); i++)
        if (MAP_NAME(m, i) == name)
            return i;
    return -1;
}

static int prim_slot_kind(Vat *v, Value *res)
{
    int64_t i = slot_index(P_RECV, P_ARG(0));
    if (i < 0) {
        *res = V_NIL;
        return PRIM_OK;
    }
    Obj *o = OBJ(P_RECV);
    int flags = (int)INT_VAL(MAP_FLAGS(OBJ(o->f[0]), i));
    Value x = o->f[1 + i];
    const char *k = "constant";
    if (is_type(x, T_METHOD))
        k = INT_VAL(OBJ(x)->f[M_FLAGS]) & METHOD_UNWRITTEN ? "unwritten"
                                                           : "method";
    else if (flags & SLOT_PARENT)
        k = "parent";
    else if (flags & SLOT_ASSIGNABLE)
        k = "assignable";
    *res = intern(v, k);
    return PRIM_OK;
}

/* Put a value, which may be a method, straight into a slot, keeping the
 * slot's kind if it exists and making a constant slot if it does not. */
static int prim_slot_at_put(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_SLOTS) || !is_type(P_ARG(0), T_SYMBOL))
        return fail(v, "a slot of an object is named by a symbol");
    int64_t i = slot_index(P_RECV, P_ARG(0));
    int flags = i < 0 ? 0 : (int)INT_VAL(MAP_FLAGS(OBJ(OBJ(P_RECV)->f[0]), i));
    if (!obj_set_slot(v, P_RECV, P_ARG(0), flags, P_ARG(1)))
        return PRIM_FAIL;
    *res = P_RECV;
    return PRIM_OK;
}

static int prim_remove_slot(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_SLOTS))
        return fail(v, "only an object has slots to remove");
    int removed = obj_remove_slot(v, P_RECV, P_ARG(0));
    if (removed < 0)
        return PRIM_FAIL;
    *res = MK_BOOL(removed);
    return PRIM_OK;
}

/*
 * `_Protect` says that the method calling it catches errors: with the
 * method's one argument, or, if it has two, those of the kind that is its
 * first with its second. The compiler
 * has seen the call and marked the method (METHOD_PROTECTS), which is what
 * catch_error in interp.c looks for, so at run time there is nothing left
 * to do. The method may be one that every vat shares: it is not written to.
 */
static int prim_protect(Vat *v, Value *res)
{
    *res = P_RECV;
    return PRIM_OK;
}

static int prim_understands(Vat *v, Value *res)
{
    Lookup lk;
    *res = MK_BOOL(vat_lookup(v, P_RECV, P_ARG(0), &lk));
    return PRIM_OK;
}

/* The object a value's lookups start from: itself for an object made of
 * slots, and for a built-in value the object in `traits` for its kind. */
static int prim_behavior(Vat *v, Value *res)
{
    *res = vat_behavior(v, P_RECV);
    return PRIM_OK;
}

/* `value _HolderOf: selector`: the object whose slot answers the message
 * for this value, found the way a send finds it; nil if nothing does. */
static int prim_holder_of(Vat *v, Value *res)
{
    Lookup lk;
    *res = vat_lookup(v, P_RECV, P_ARG(0), &lk) ? lk.holder : V_NIL;
    return PRIM_OK;
}

/* `value _Reach: selector`: what a message from another vat would come to:
 * #none, #open, #private, #slot or #closed (outside_reach). */
static int prim_reach(Vat *v, Value *res)
{
    static const char *const names[] = {"none", "open", "private", "slot",
                                        "closed"};
    if (!is_type(P_ARG(0), T_SYMBOL))
        return fail(v, KIND("argument") "a message is named by a symbol");
    *res = intern(v, names[outside_reach(v, P_RECV, P_ARG(0))]);
    return PRIM_OK;
}

/* `anObject _Open: names`: let other vats call the methods in these slots. A
 * slot that is no method is passed by; a name that is no slot is an error. */
static int prim_open(Vat *v, Value *res)
{
    Value names = P_ARG(0);
    if (!is_type(names, T_ARRAY))
        return fail(v, KIND("argument") "the names to open are an array");
    for (int change = 0; change < 2; change++) /* all of it, or none */
        for (size_t i = 0; i < obj_size(OBJ(names)); i++) {
            Value name = OBJ(names)->f[i];
            int64_t at = slot_index(P_RECV, name);
            if (at < 0) {
                if (is_type(name, T_SYMBOL))
                    vat_error(v, KIND("missing") "there is no slot '%.*s' to open",
                              (int)bytes_len(OBJ(name)), bytes_ptr(OBJ(name)));
                else
                    vat_error(v, KIND("argument") "a slot is named by a symbol");
                return PRIM_FAIL;
            }
            Value m = OBJ(P_RECV)->f[1 + at];
            if (!is_type(m, T_METHOD))
                continue;
            if (is_shared(v, m)) {
                vat_frozen(v);
                return PRIM_FAIL;
            }
            if (change)
                OBJ(m)->f[M_FLAGS] =
                    MK_INT(INT_VAL(OBJ(m)->f[M_FLAGS]) & ~METHOD_CLOSED);
        }
    *res = P_RECV;
    return PRIM_OK;
}

/* `_Traits`: the object all that is built in is found in. For the kernel and
 * the libraries, whose methods name what has power here and hold it in no
 * slot, from where anything could take it. */
static int prim_traits(Vat *v, Value *res)
{
    *res = v->wk[WK_TRAITS];
    return PRIM_OK;
}

static int prim_slot_at(Vat *v, Value *res)
{
    int64_t i = slot_index(P_RECV, P_ARG(0));
    *res = i < 0 ? V_NIL : OBJ(P_RECV)->f[1 + i];
    return PRIM_OK;
}

static int method_get(Vat *v, Value *res, int field)
{
    if (!is_type(P_RECV, T_METHOD))
        return fail(v, "not a method");
    *res = OBJ(P_RECV)->f[field];
    return PRIM_OK;
}

static int method_set(Vat *v, Value *res, int field)
{
    if (!is_type(P_RECV, T_METHOD))
        return fail(v, "not a method");
    if (is_shared(v, P_RECV)) {
        vat_frozen(v);
        return PRIM_FAIL;
    }
    OBJ(P_RECV)->f[field] = P_ARG(0);
    *res = P_RECV;
    return PRIM_OK;
}

static int prim_method_name(Vat *v, Value *res) { return method_get(v, res, M_NAME); }
static int prim_method_source(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_METHOD))
        return fail(v, "not a method");
    *res = method_source(v, P_RECV);
    return PRIM_OK;
}
static int prim_method_intent(Vat *v, Value *res) { return method_get(v, res, M_INTENT); }
static int prim_method_origin(Vat *v, Value *res) { return method_get(v, res, M_ORIGIN); }
static int prim_method_status(Vat *v, Value *res) { return method_get(v, res, M_STATUS); }
static int prim_method_set_intent(Vat *v, Value *res) { return method_set(v, res, M_INTENT); }
static int prim_method_set_origin(Vat *v, Value *res) { return method_set(v, res, M_ORIGIN); }
static int prim_method_set_status(Vat *v, Value *res) { return method_set(v, res, M_STATUS); }
static int prim_method_examples(Vat *v, Value *res) { return method_get(v, res, M_EXAMPLES); }
static int prim_method_set_examples(Vat *v, Value *res) { return method_set(v, res, M_EXAMPLES); }

/*
 * `aMethod _RunOn: anObject` runs a method of no arguments with anObject
 * as self, without the method being in any slot. It is how the examples of
 * a declared method are tried.
 */
static int prim_method_run_on(Vat *v, Value *res)
{
    (void)res;
    if (!is_type(P_RECV, T_METHOD) ||
        INT_VAL(OBJ(P_RECV)->f[M_NARGS]) != 0 ||
        (INT_VAL(OBJ(P_RECV)->f[M_FLAGS]) & (METHOD_BLOCK | METHOD_UNWRITTEN)))
        return fail(v, "only a written method of no arguments can be run");
    PUSH(P_ARG(0));
    PUSH(P_RECV);
    Obj *c = vat_new_context(v);
    POPN(2);
    if (!c)
        return PRIM_FAIL;
    OBJ(v->ctx)->f[C_SP] = MK_INT(v->pbase);
    v->ctx = VAL(c);
    return PRIM_ACTIVATED;
}

/* ------------------------------------------------------------------ ports */

/*
 * Asking a port suspends the vat. The primitive leaves nil as its result;
 * the host's reply replaces it before the vat runs again.
 */
static int prim_port_call(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_PORT))
        return fail(v, "only a port can be asked");
    if (!is_str(P_ARG(0)))
        return fail(v, "a port is asked with a string");
    if (!attempt_allows(v, P_RECV))
        return fail(v, KIND("attempt") "this port may not be asked inside the attempt: "
                       "what it does could not be undone");
    v->wait_request = P_ARG(0);
    v->wait_name = OBJ(P_RECV)->f[PORT_NAME];
    v->wait_port = INT_VAL(OBJ(P_RECV)->f[PORT_ID]);
    v->waiting = 1;
    v->shown = 0;
    *res = V_NIL;
    return PRIM_OK;
}

/* The same, for an answer that is wanted as bytes. What is left on the stack
 * for the answer to replace says so (skep_reply). */
static int prim_port_bytes(Vat *v, Value *res)
{
    int done = prim_port_call(v, res);
    if (done == PRIM_OK)
        *res = V_FALSE;
    return done;
}

static int prim_port_name(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_PORT))
        return fail(v, "not a port");
    *res = OBJ(P_RECV)->f[PORT_NAME];
    return PRIM_OK;
}

/* ----------------------------------------------- promises and far references */

static int prim_promise_state(Vat *v, Value *res)
{
    static const char *const names[] = {"pending", "resolved", "broken"};
    if (!is_type(P_RECV, T_PROMISE))
        return fail(v, "not a promise");
    *res = intern(v, names[INT_VAL(OBJ(P_RECV)->f[PR_STATE])]);
    return PRIM_OK;
}

/* What a promise was resolved with, or the error that broke it. This is
 * for printing; code gets at the value by reacting to the promise. */
static int prim_promise_value(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_PROMISE))
        return fail(v, "not a promise");
    *res = OBJ(P_RECV)->f[PR_VALUE];
    return PRIM_OK;
}

/* Two far references are equal when they point at the same object. */
static int prim_far_eq(Vat *v, Value *res)
{
    Value a = P_RECV, b = P_ARG(0);
    *res = MK_BOOL(a == b ||
                   (is_type(a, T_FAR) && is_type(b, T_FAR) &&
                    OBJ(a)->f[FAR_VAT] == OBJ(b)->f[FAR_VAT] &&
                    OBJ(a)->f[FAR_ID] == OBJ(b)->f[FAR_ID]));
    return PRIM_OK;
}

/* ----------------------------------------------------------------- blocks */

static int prim_block_value(Vat *v, Value *res)
{
    (void)res;
    if (!is_type(P_RECV, T_BLOCK))
        return fail(v, "not a block");
    int argc = v->pargc;
    Obj *m = OBJ(OBJ(P_RECV)->f[B_METHOD]);
    if (INT_VAL(m->f[M_NARGS]) != argc) {
        vat_error(v, "this block takes %d argument(s), not %d",
                  (int)INT_VAL(m->f[M_NARGS]), argc);
        return PRIM_FAIL;
    }
    PUSH(OBJ(P_RECV)->f[B_SELF]);
    PUSH(OBJ(P_RECV)->f[B_METHOD]);
    Obj *c = vat_new_context(v);
    POPN(2);
    if (!c)
        return PRIM_FAIL;
    Obj *b = OBJ(P_RECV);
    c->f[C_OUTER] = b->f[B_OUTER];
    c->f[C_HOME] = b->f[B_HOME];
    for (int i = 0; i < argc; i++)
        c->f[C_FIXED + i] = P_ARG(i);
    OBJ(v->ctx)->f[C_SP] = MK_INT(v->pbase); /* pop the block and arguments */
    v->ctx = VAL(c);
    return PRIM_ACTIVATED;
}

/* ----------------------------------------------------------------- system */

/* ------------------------------------------------------------------ table */

/*
 * What an attempt could not undo is refused inside one: starting, ending
 * or changing a vat, and going on from a halted turn. (A port is refused
 * unless the attempt names it, in prim_port_call.)
 */
#define OUTSIDE(name, what)                                                  \
    static int outside_##name(Vat *v, Value *res)                           \
    {                                                                        \
        return attempt_refuses(v, what) ? PRIM_FAIL : name(v, res);          \
    }
OUTSIDE(vat_start_prim, "a vat is not started")
OUTSIDE(vat_fork_prim, "a vat is not copied")
OUTSIDE(vat_end_prim, "a vat is not ended")
OUTSIDE(vat_stop_prim, "a vat is not stopped")
OUTSIDE(vat_resume_prim, "a vat is not started again")
OUTSIDE(vat_collect_prim, "a vat is not collected")
OUTSIDE(vat_limit_prim, "a vat's limits are not changed")
OUTSIDE(vat_supervisor_prim, "a vat's supervisor is not changed")
OUTSIDE(vat_halts_prim, "whether a vat keeps failed turns is not changed")
OUTSIDE(vat_spare_prim, "whether a vat is spared is not changed")
OUTSIDE(halt_request_prim, "a turn does not halt")
OUTSIDE(pause_prim, "a turn does not pause")
OUTSIDE(halt_retry_prim, "a halted turn is not taken up")
OUTSIDE(halt_proceed_prim, "a halted turn is not taken up")
OUTSIDE(halt_restart_prim, "a halted turn is not taken up")
OUTSIDE(halt_return_prim, "a halted turn is not taken up")
OUTSIDE(halt_end_prim, "a halted turn is not given up")
OUTSIDE(halt_arm_prim, "a turn is not stepped")

/* Did the host begin the turn that is running, and not a message? */
static int prim_host_turn(Vat *v, Value *res)
{
    *res = MK_BOOL(!v->turn_queued);
    return PRIM_OK;
}

const PrimDef skep_prims[] = {
    /* The first four are in the order of the instructions that push the
     * same thing, OP_PUSH_SELF to OP_PUSH_FALSE. */
    {"_Self", 0, prim_self},
    {"_Nil", 0, prim_nil},
    {"_True", 0, prim_true},
    {"_False", 0, prim_false},
    {"_NumAdd:", 1, prim_num_add},
    {"_NumSub:", 1, prim_num_sub},
    {"_NumMul:", 1, prim_num_mul},
    {"_NumDiv:", 1, prim_num_div},
    {"_NumLT:", 1, prim_num_lt},
    {"_NumLE:", 1, prim_num_le},
    {"_NumGT:", 1, prim_num_gt},
    {"_NumGE:", 1, prim_num_ge},
    {"_NumEQ:", 1, prim_num_eq},
    {"_IntDiv:", 1, prim_int_div},
    {"_IntMod:", 1, prim_int_mod},
    {"_BitAnd:", 1, prim_bit_and},
    {"_BitOr:", 1, prim_bit_or},
    {"_BitXor:", 1, prim_bit_xor},
    {"_BitShift:", 1, prim_bit_shift},
    {"_IntLimbs", 0, prim_int_limbs},
    {"_LimbsAsInteger:", 1, prim_limbs_as_int},
    {"_IntPrintString", 0, prim_int_print_string},
    {"_IntAsCharacter", 0, prim_int_as_character},
    {"_IntAsByte", 0, prim_int_as_byte},
    {"_IntAsFloat", 0, prim_int_as_float},
    {"_FloatPrintString", 0, prim_float_print_string},
    {"_FloatTruncated", 0, prim_float_truncated},
    {"_Sqrt", 0, prim_float_sqrt},
    {"_X25519:", 1, crypt_x25519_prim},
    {"_Blake2b", 0, crypt_blake2b_prim},
    {"_Seal:Nonce:With:", 3, crypt_seal_prim},
    {"_Open:Nonce:With:", 3, crypt_open_prim},
    {"_StrSize", 0, prim_str_size},
    {"_StrHash", 0, prim_str_hash},
    {"_StrConcat:", 1, prim_str_concat},
    {"_StrEQ:", 1, prim_str_eq},
    {"_StrAt:", 1, prim_str_at},
    {"_StrCodeAt:", 1, prim_str_code_at},
    {"_StrFrom:To:", 2, prim_str_from_to},
    {"_StrPast:From:", 2, prim_str_past},
    {"_StrAsText", 0, prim_str_as_text},
    {"_StrAsBytes", 0, prim_str_as_bytes},
    {"_StrAsSymbol", 0, prim_str_as_symbol},
    {"_StrAsFloat", 0, prim_str_as_float},
    {"_StrPrint", 0, prim_str_print},
    {"_Output", 0, prim_output},
    {"_Output:", 1, prim_output_set},
    {"_SymAsString", 0, prim_sym_as_string},
    {"_ArrayNew:", 1, prim_array_new},
    {"_ArrayFrom:Size:", 2, prim_array_from_size},
    {"_ArraySize", 0, prim_array_size},
    {"_ArrayAt:", 1, prim_array_at},
    {"_ArrayAt:Put:", 2, prim_array_at_put},
    {"_Clone", 0, prim_clone},
    {"_Eq:", 1, prim_eq},
    {"_AddSlots:", 1, prim_add_slots},
    {"_SlotNames", 0, prim_slot_names},
    {"_ObjPrintString", 0, prim_obj_print_string},
    {"_Error:", 1, prim_error},
    {"_ErrorShown:", 1, prim_error_shown},
    {"_Error:Kind:", 2, prim_error_kind},
    {"_Restart", 0, prim_restart},
    {"_Value", 0, prim_block_value},
    {"_Value:", 1, prim_block_value},
    {"_Value:With:", 2, prim_block_value},
    {"_Value:With:With:", 3, prim_block_value},
    {"_Value:With:With:With:", 4, prim_block_value},
    {"_Perform:With:", 2, vat_perform},
    {"_Refuse:With:", 2, vat_refuse},
    {"_Kind", 0, prim_kind},
    {"_SlotKind:", 1, prim_slot_kind},
    {"_SlotAt:", 1, prim_slot_at},
    {"_Understands:", 1, prim_understands},
    {"_Behavior", 0, prim_behavior},
    {"_HolderOf:", 1, prim_holder_of},
    {"_Reach:", 1, prim_reach},
    {"_Open:", 1, prim_open},
    {"_Traits", 0, prim_traits},
    {"_SlotAt:Put:", 2, prim_slot_at_put},
    {"_RemoveSlot:", 1, prim_remove_slot},
    {"_Protect", 0, prim_protect},
    {"_MethodName", 0, prim_method_name},
    {"_MethodSource", 0, prim_method_source},
    {"_MethodIntent", 0, prim_method_intent},
    {"_MethodOrigin", 0, prim_method_origin},
    {"_MethodStatus", 0, prim_method_status},
    {"_MethodIntent:", 1, prim_method_set_intent},
    {"_MethodOrigin:", 1, prim_method_set_origin},
    {"_MethodStatus:", 1, prim_method_set_status},
    {"_MethodExamples", 0, prim_method_examples},
    {"_MethodExamples:", 1, prim_method_set_examples},
    {"_MethodParts", 0, method_parts_prim},
    {"_MethodFrom:", 1, method_from_prim},
    {"_MethodFromTrusted:", 1, method_from_trusted_prim},
    {"_RunOn:", 1, prim_method_run_on},
    {"_EventualSend:With:", 2, vat_eventual_send},
    {"_EventualTell:With:", 2, vat_eventual_tell},
    {"_PromiseWhen:Broken:", 2, vat_promise_when},
    {"_PromiseState", 0, prim_promise_state},
    {"_PromiseValue", 0, prim_promise_value},
    {"_FarEq:", 1, prim_far_eq},
    {"_VatStart:Supervisor:Owning:", 3, outside_vat_start_prim},
    {"_VatCurrent", 0, vat_current_prim},
    {"_HostTurn", 0, prim_host_turn},
    {"_EnvironmentVats", 0, vat_all_prim},
    {"_VatInfo:", 1, vat_info_prim},
    {"_VatRoot", 0, vat_root_prim},
    {"_VatStarted", 0, vat_started_prim},
    {"_VatTraits", 0, vat_traits_prim},
    {"_VatStop", 0, outside_vat_stop_prim},
    {"_VatCollect", 0, outside_vat_collect_prim},
    {"_VatLimit:To:", 2, outside_vat_limit_prim},
    {"_ResolverPromise", 0, resolver_promise_prim},
    {"_Resolver:Settle:With:", 3, resolver_settle_prim},
    {"_VatResume", 0, outside_vat_resume_prim},
    {"_VatEnd", 0, outside_vat_end_prim},
    {"_VatSupervisor:", 1, outside_vat_supervisor_prim},
    {"_VatFork:", 1, outside_vat_fork_prim},
    {"_AttemptBegin:", 1, attempt_begin_prim},
    {"_AttemptUndo:", 1, attempt_undo_prim},
    {"_AttemptKeep", 0, attempt_keep_prim},
    {"_VatHalts:", 1, outside_vat_halts_prim},
    {"_VatSpare:", 1, outside_vat_spare_prim},
    {"_OutsideRefs", 0, vat_outside_refs_prim},
    {"_VatHalted", 0, vat_halted_prim},
    {"_Halt", 0, outside_halt_request_prim},
    {"_Pause", 0, outside_pause_prim},
    {"_HaltInfo:", 1, halt_info_prim},
    {"_HaltRetry", 0, outside_halt_retry_prim},
    {"_HaltProceed:", 1, outside_halt_proceed_prim},
    {"_HaltRestart:", 1, outside_halt_restart_prim},
    {"_HaltReturn:From:", 2, outside_halt_return_prim},
    {"_HaltEnd", 0, outside_halt_end_prim},
    {"_CtxSender", 0, ctx_sender_prim},
    {"_CtxReceiver", 0, ctx_receiver_prim},
    {"_CtxSelector", 0, ctx_selector_prim},
    {"_CtxIsBlock", 0, ctx_is_block_prim},
    {"_CtxFinished", 0, ctx_finished_prim},
    {"_CtxSource", 0, ctx_source_prim},
    {"_CtxNames", 0, ctx_names_prim},
    {"_CtxArguments", 0, ctx_arguments_prim},
    {"_CtxLocal:", 1, ctx_local_prim},
    {"_CtxLocal:Put:", 2, ctx_set_local_prim},
    {"_CtxPc", 0, ctx_pc_prim},
    {"_CtxDepth", 0, ctx_depth_prim},
    {"_CtxCodeAt:", 1, ctx_code_prim},
    {"_CtxLiteralAt:", 1, ctx_literal_prim},
    {"_CtxStackAt:", 1, ctx_stack_prim},
    {"_Opcodes", 0, opcodes_prim},
    {"_Primitives", 0, primitives_prim},
    {"_HaltArm:", 1, outside_halt_arm_prim},
    {"_PortCall:", 1, prim_port_call},
    {"_PortBytes:", 1, prim_port_bytes},
    {"_PortName", 0, prim_port_name},
};

const int skep_nprims = (int)(sizeof skep_prims / sizeof skep_prims[0]);

/* Compiled code names a primitive by its place in the table, so a boot
 * image is good only for a VM with the same table. */
uint64_t prims_stamp(uint64_t h)
{
    for (int i = 0; i < skep_nprims; i++) {
        for (const char *c = skep_prims[i].name; *c; c++)
            h = (h ^ (uint8_t)*c) * 0x100000001b3u;
        h = (h ^ (uint64_t)skep_prims[i].argc) * 0x100000001b3u;
    }
    return h;
}

int prim_find(const char *name, size_t len, int argc)
{
    for (int i = 0; i < skep_nprims; i++)
        if (strlen(skep_prims[i].name) == len &&
            memcmp(skep_prims[i].name, name, len) == 0 &&
            skep_prims[i].argc == argc)
            return i;
    return -1;
}

/*
 * What a link is encrypted with: four functions of bytes to bytes, which
 * depend on nothing else and change nothing. How they are put together,
 * the handshake, is Skep (lib/noise.skep).
 *
 * The functions are Monocypher's (src/monocypher.c, version 4.0.2, by Loup
 * Vaillant; public domain or BSD). That file is what is left of it when all
 * that is not needed here is taken out: lines were removed from it and none
 * was changed, so `diff` with the original shows what is missing and
 * nothing else. It is not to be edited.
 *
 * They are in C because of what they are for: they take the same time
 * whatever the key is, which code run by an interpreter that allocates
 * cannot promise, and many people have looked at them.
 */
#include "monocypher.h"
#include "vm.h"

#include <string.h>

#define P_RECV (OBJ(v->ctx)->f[v->pbase])
#define P_ARG(i) (OBJ(v->ctx)->f[v->pbase + 1 + (i)])
#define BYTES(x) ((uint8_t *)bytes_ptr(OBJ(x)))
#define TAG 16

static int fail(Vat *v, const char *msg)
{
    vat_error(v, KIND("argument") "%s", msg);
    return PRIM_FAIL;
}

static int is_bytes(Value x, size_t n)
{
    return is_type(x, T_STRING) && bytes_len(OBJ(x)) == n;
}

/* `aSecretKey _X25519: aPublicKey`: what both have in common, 32 bytes.
 * The public key of a secret one is what it has in common with 9. */
int crypt_x25519_prim(Vat *v, Value *res)
{
    if (!is_bytes(P_RECV, 32) || !is_bytes(P_ARG(0), 32))
        return fail(v, "a key is a string of 32 bytes");
    uint8_t out[32];
    crypto_x25519(out, BYTES(P_RECV), BYTES(P_ARG(0)));
    *res = str_new(v, (char *)out, sizeof out);
    crypto_wipe(out, sizeof out);
    return PRIM_OK;
}

/* `aString _Blake2b`: its hash, 64 bytes. */
int crypt_blake2b_prim(Vat *v, Value *res)
{
    if (!is_type(P_RECV, T_STRING))
        return fail(v, "not a string");
    uint8_t out[64];
    crypto_blake2b(out, sizeof out, BYTES(P_RECV), bytes_len(OBJ(P_RECV)));
    *res = str_new(v, (char *)out, sizeof out);
    return PRIM_OK;
}

static int sealing(Vat *v)
{
    if (!is_type(P_RECV, T_STRING) || !is_bytes(P_ARG(0), 32) ||
        !is_bytes(P_ARG(1), 12) || !is_type(P_ARG(2), T_STRING)) {
        fail(v, "to seal or open takes a string, a key of 32 bytes, a number "
                "used once of 12, and a string that goes with it");
        return 0;
    }
    return 1;
}

/* `aString _Seal: key Nonce: once With: seen`: encrypted, and 16 bytes that
 * only who has the key could have made of it and of what goes with it
 * (ChaCha20-Poly1305, RFC 8439). */
int crypt_seal_prim(Vat *v, Value *res)
{
    if (!sealing(v))
        return PRIM_FAIL;
    size_t n = bytes_len(OBJ(P_RECV));
    Obj *o = bytes_alloc(v, T_STRING, n + TAG);
    uint8_t *to = (uint8_t *)bytes_ptr(o);
    crypto_aead_ctx c;
    crypto_aead_init_ietf(&c, BYTES(P_ARG(0)), BYTES(P_ARG(1)));
    crypto_aead_write(&c, to, to + n, BYTES(P_ARG(2)),
                      bytes_len(OBJ(P_ARG(2))), BYTES(P_RECV), n);
    crypto_wipe(&c, sizeof c);
    *res = VAL(o);
    return PRIM_OK;
}

/* `aString _Open: key Nonce: once With: seen`: the other way, or nil if it
 * was not made with these or is not what was made. */
int crypt_open_prim(Vat *v, Value *res)
{
    if (!sealing(v))
        return PRIM_FAIL;
    size_t n = bytes_len(OBJ(P_RECV));
    *res = V_NIL;
    if (n < TAG)
        return PRIM_OK;
    n -= TAG;
    Obj *o = bytes_alloc(v, T_STRING, n);
    crypto_aead_ctx c;
    crypto_aead_init_ietf(&c, BYTES(P_ARG(0)), BYTES(P_ARG(1)));
    int wrong = crypto_aead_read(&c, (uint8_t *)bytes_ptr(o), BYTES(P_RECV) + n,
                                 BYTES(P_ARG(2)), bytes_len(OBJ(P_ARG(2))),
                                 BYTES(P_RECV), n);
    crypto_wipe(&c, sizeof c);
    if (!wrong)
        *res = VAL(o);
    return PRIM_OK;
}

/*
 * vm.h - internal definitions shared by the VM sources.
 *
 * Read SPEC.md first: it explains the object model this header encodes.
 */
#ifndef SKEP_VM_H
#define SKEP_VM_H

#include "skep.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------ values */

/*
 * A Value is one 64-bit word.
 *
 *   ...xxx1   small integer, 63 bits, value in the upper bits
 *   ...x000   pointer to a heap object (objects are 8-byte aligned)
 *   0x02      nil        0x0A  true        0x12  false
 *
 * The word 0 is never a valid Value; the symbol table uses it for "empty".
 */
typedef uint64_t Value;
typedef SkepVat Vat;

#define IS_INT(v) (((v)&1u) != 0)
#define MK_INT(i) ((Value)(((uint64_t)(int64_t)(i) << 1) | 1u))
#define INT_VAL(v) ((int64_t)(v) >> 1)
#define SMALLINT_MAX ((int64_t)0x3FFFFFFFFFFFFFFF)
#define SMALLINT_MIN (-SMALLINT_MAX - 1)

#define V_NIL ((Value)0x02)
#define V_TRUE ((Value)0x0A)
#define V_FALSE ((Value)0x12)
#define MK_BOOL(c) ((c) ? V_TRUE : V_FALSE)

#define IS_PTR(v) ((((v)&7u) == 0) && ((v) != 0))

/* ----------------------------------------------------------------- objects */

/*
 * Every heap object starts with one header word followed by `size` payload
 * words. The low three bits of the header say what the word is:
 *
 *   110   a live header: size << 16 | type << 8 | 6
 *   000   the object has been copied by the collector; the word is the
 *         address of the copy
 *   100   the object has been replaced (see vat_become); the word, minus the
 *         tag, is the address of its replacement
 */
typedef struct Obj {
    uint64_t hdr;
    Value f[];
} Obj;

#define HDR_TAG 6u
#define HDR_BECOME 4u
#define MK_HDR(type, nwords) \
    (((uint64_t)(nwords) << 16) | ((uint64_t)(type) << 8) | HDR_TAG)

#define OBJ(v) ((Obj *)(uintptr_t)(v))
#define VAL(o) ((Value)(uintptr_t)(o))

enum {
    T_SLOTS = 1, /* f[0] = map, f[1..] = slot values                      */
    T_MAP,       /* f[0] = slot count, then (name, setter, flags) triples */
    T_ARRAY,     /* f[0..] = elements                                     */
    T_STRING,    /* raw: f[0] = byte length, f[1] = hash, then bytes      */
    T_SYMBOL,    /* raw, same layout as T_STRING; interned                */
    T_BYTES,     /* raw, same layout; holds bytecode                      */
    T_FLOAT,     /* raw: f[0] = the bits of a double                      */
    T_METHOD,    /* see M_* below                                         */
    T_BLOCK,     /* see B_* below                                         */
    T_CONTEXT,   /* see C_* below                                         */
    T_PORT       /* see PORT_* below                                      */
};

static inline int obj_type(const Obj *o) { return (int)((o->hdr >> 8) & 0xFF); }
static inline size_t obj_size(const Obj *o) { return (size_t)(o->hdr >> 16); }
static inline int is_type(Value v, int t)
{
    return IS_PTR(v) && obj_type(OBJ(v)) == t;
}

/* Raw byte objects. */
static inline size_t bytes_len(const Obj *o) { return (size_t)o->f[0]; }
static inline char *bytes_ptr(Obj *o) { return (char *)&o->f[2]; }

/* Maps: the shape shared by every object cloned from the same literal. */
enum { SLOT_PARENT = 1, SLOT_ASSIGNABLE = 2 };
#define MAP_N(m) INT_VAL((m)->f[0])
#define MAP_NAME(m, i) ((m)->f[1 + 3 * (i)])
#define MAP_SETTER(m, i) ((m)->f[2 + 3 * (i)])
#define MAP_FLAGS(m, i) ((m)->f[3 + 3 * (i)])

/* Methods (and the code of blocks, which are methods with METHOD_BLOCK set). */
enum {
    M_CODE,
    M_LITS,
    M_NARGS,
    M_NTEMPS,
    M_MAXSTACK,
    M_NAME,
    M_FLAGS,
    M_SOURCE,
    M_PRIM,   /* primitive number if the method only wraps a primitive */
    M_CACHES, /* inline caches: IC_WORDS words per send site */
    M_INTENT, /* what the method is meant to do, as a string, or nil */
    M_ORIGIN, /* nil for code written by hand, else a symbol */
    M_STATUS, /* nil, or a symbol such as #probation */
    M_EXAMPLES, /* nil, or an array of methods that must each answer true */
    M_SIZE
};
/* METHOD_UNWRITTEN: declared with `?`; it has a description and no body.
 * METHOD_PROTECTS: an error raised beneath a context running this method
 * ends there, and the method's first argument handles it (catch_error). */
enum { METHOD_BLOCK = 1, METHOD_UNWRITTEN = 2, METHOD_PROTECTS = 4 };

/*
 * Ports: handles on services the host provides. Skep code cannot make one,
 * so holding a port is what gives code the right to use it.
 */
enum { PORT_NAME, PORT_ID, PORT_SIZE };

/* Block closures. */
enum { B_METHOD, B_OUTER, B_HOME, B_SELF, B_SIZE };

/*
 * Contexts: one per activation, allocated in the vat's heap. Because the whole
 * execution state lives in ordinary heap objects, a vat can be suspended,
 * snapshotted or moved at any safepoint.
 *
 * C_SP is the index of the next free word of f[]. C_PC is -1 once the
 * activation has returned.
 */
enum {
    C_SENDER,
    C_METHOD,
    C_PC,
    C_SP,
    C_SELF,
    C_OUTER, /* blocks: the context the block was created in */
    C_HOME,  /* blocks: the method context a ^ returns from */
    C_DEPTH, /* distance from the bottom of the call chain */
    C_FIXED  /* arguments, then temporaries, then the evaluation stack */
};

/* ---------------------------------------------------------------- bytecode */

enum {
    OP_PUSH_SELF,
    OP_PUSH_NIL,
    OP_PUSH_TRUE,
    OP_PUSH_FALSE,
    OP_PUSH_LIT,    /* k                                            */
    OP_PUSH_INT8,   /* signed byte                                  */
    OP_PUSH_LOCAL,  /* i                                            */
    OP_STORE_LOCAL, /* i          (value stays on the stack)        */
    OP_PUSH_OUTER,  /* depth i                                      */
    OP_STORE_OUTER, /* depth i                                      */
    OP_POP,
    OP_SEND,        /* k argc site  selector is literal k           */
    OP_PRIM,        /* p argc     primitive number p                */
    OP_ASSIGN_SELF, /* ksetter kname define                         */
    OP_MAKE_OBJECT, /* k          literal k is the map              */
    OP_MAKE_ARRAY,  /* n                                            */
    OP_MAKE_BLOCK,  /* k          literal k is the block's method   */
    OP_RETURN,      /* return top of stack to the sender            */
    OP_RETURN_SELF, /* return self to the sender                    */
    OP_NLR,         /* return top of stack from the home method     */
    OP_JUMP,          /* hi lo      forward                         */
    OP_JUMP_BACK,     /* hi lo      backward; a safepoint           */
    OP_JUMP_IF_TRUE,  /* hi lo      pops a boolean                  */
    OP_JUMP_IF_FALSE  /* hi lo      pops a boolean                  */
};

/*
 * Inline caches. Each OP_SEND has a site number; site s owns IC_WORDS words
 * of its method's cache array. An entry remembers where a lookup ended, not
 * what it found: the slot is read afresh on every hit.
 *
 * An entry is valid for a receiver when the global epoch is unchanged, the
 * receiver's key matches (its map, or for non-slot values the object its
 * lookups start from) and, if the lookup went past the receiver's own slots,
 * the receiver's one parent slot still holds the same object. Receivers with
 * more than one parent slot are not cached.
 */
enum { IC_KEY, IC_HOP, IC_HOLDER, IC_INFO, IC_EPOCH, IC_WORDS };
enum { IC_READ_OWN = 1, IC_READ_HELD, IC_WRITE_OWN, IC_WRITE_HELD };
#define IC_NO_SITE 255
#define IC_MK_INFO(kind, index, hop) \
    MK_INT((int64_t)(kind) | ((int64_t)(index) << 4) | ((int64_t)((hop) + 1) << 28))
#define IC_KIND(info) ((int)(INT_VAL(info) & 15))
#define IC_INDEX(info) ((INT_VAL(info) >> 4) & 0xFFFFFF)
#define IC_HOPIDX(info) ((INT_VAL(info) >> 28) - 1)

/* -------------------------------------------------------------- primitives */

enum { PRIM_OK, PRIM_FAIL, PRIM_ACTIVATED, PRIM_RESTART };
typedef int (*PrimFn)(Vat *v, Value *res);
typedef struct PrimDef {
    const char *name;
    int argc;
    PrimFn fn;
} PrimDef;
extern const PrimDef skep_prims[];
extern const int skep_nprims;
int prim_find(const char *name, size_t len, int argc);
int vat_perform(Vat *v, Value *res); /* the _Perform:With: primitive */
Value vat_plain_string(Vat *v, Value x);
int obj_remove_slot(Vat *v, Value obj, Value name);

/* --------------------------------------------------------------------- vat */

enum {
    WK_OBJECT, /* the root every lookup falls back to */
    WK_NUMBER,
    WK_INTEGER,
    WK_FLOAT,
    WK_STRING,
    WK_SYMBOL,
    WK_ARRAY,
    WK_BLOCK,
    WK_NIL,
    WK_BOOLEAN,
    WK_TRUE,
    WK_FALSE,
    WK_PORT,
    WK_ERROR,
    WK_ERROR_PROTO, /* (| parent* = traits error. message. trace. summary |) */
    WK_TRAITS,
    WK_EMPTY_MAP,
    WK_SYM_PRINTSTRING,
    WK_SYM_NOT_UNDERSTOOD, /* notUnderstood:with: */
    WK_SYM_UNWRITTEN,      /* unwritten:with:     */
    WK_COUNT
};

#define ROOT_STACK 512

struct SkepVat {
    /* heap: one semispace; the other is allocated only while collecting */
    uint8_t *space, *top, *limit;
    uint8_t *to_top;
    size_t space_size, live_after_gc;
    int gc_stress, in_gc;

    /* roots */
    Value ctx;    /* the running context, or nil */
    Value result; /* result of the last completed turn */
    Value lobby;
    Value wk[WK_COUNT];
    Value stack[ROOT_STACK]; /* values C code needs kept alive */
    int nstack;
    Value prim_method; /* wrapper method whose primitive is running, or nil */
    Value wait_request; /* what a waiting vat asked its port, or nil */
    Value *symtab;
    size_t symcap, symcount;

    /* A waiting vat is an ordinary suspended vat plus its unanswered
     * request. The reply becomes the value of the send that asked. */
    int waiting, pending_error, trapping;
    int64_t wait_port, nports;

    /* primitive call window: receiver at pbase, arguments after it */
    int64_t pbase;
    int pargc;

    SkepHost host;
    uint64_t gc_count, instr_count, yield_count, alloc_bytes;
    uint64_t send_count, ic_hits;
    int64_t epoch; /* bumped whenever a cached lookup could go stale */
    char err[512];
    char err_plain[512]; /* the same message with every value left out */
    char trace[2048];
};

/* Values held by C code across an allocation must live on this stack. */
void vat_push(Vat *v, Value x);
#define PUSH(x) vat_push(v, (x))
#define POPN(n) (v->nstack -= (n))
#define ST(i) (v->stack[v->nstack - 1 - (i)])

/* heap.c */
Obj *vat_alloc(Vat *v, int type, size_t nwords);        /* payload not set */
Obj *vat_alloc_values(Vat *v, int type, size_t nwords); /* payload = nil   */
void vat_gc(Vat *v, size_t need);
void vat_become(Vat *v, Value old, Value replacement);
void vat_fatal(const char *msg);

/* object.c */
Obj *bytes_alloc(Vat *v, int type, size_t len);
Value str_new(Vat *v, const char *s, size_t len);
Value sym_intern(Vat *v, const char *s, size_t len);
Value float_new(Vat *v, double d);
double float_val(Value x);
Value obj_set_slot(Vat *v, Value obj, Value name, int flags, Value value);

typedef struct Lookup {
    int kind; /* LK_NONE, LK_READ or LK_WRITE */
    Value holder;
    int64_t index;
    Value value;
    int flags; /* the slot's SLOT_* flags */
    /* How an inline cache may remember this result; key 0 means not at all. */
    Value key, hopval;
    int64_t hopidx;
} Lookup;
enum { LK_NONE, LK_READ, LK_WRITE };
int vat_lookup(Vat *v, Value recv, Value sel, Lookup *out);
Value vat_behavior(Vat *v, Value x);
void vat_describe(Vat *v, Value x, char *buf, size_t n);

/* interp.c */
int vat_error(Vat *v, const char *fmt, ...);
int vat_start(Vat *v, Value method);
/* Expects ST(0) = method and ST(1) = self; returns NULL with an error set. */
Obj *vat_new_context(Vat *v);

/* compile.c */
enum {
    COMPILE_STATEMENT, /* one top-level statement; self is the lobby */
    COMPILE_METHODS    /* slot definitions that are all methods, compiled
                          at run time: no primitives, nothing evaluated */
};
int skep_compile(Vat *v, const char *src, size_t len, size_t *pos, Value *out,
                 int mode);

/* prelude_data.c (generated) */
extern const char skep_prelude[];
extern const size_t skep_prelude_len;

#endif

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
typedef SkepEnv Env;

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
    T_STRING,    /* raw: f[0] = length in bytes, f[1] = how many
                    characters that is, then the bytes, which are UTF-8
                    and never anything else, then see str_place (object.c) */
    T_SYMBOL,    /* raw: f[0] = length, f[1] = hash, the bytes; interned  */
    T_BYTES,     /* raw: f[0] = f[1] = length, then the bytes, which may
                    be any. Also what holds bytecode                      */
    T_FLOAT,     /* raw: f[0] = the bits of a double                      */
    T_METHOD,    /* see M_* below                                         */
    T_BLOCK,     /* see B_* below                                         */
    T_CONTEXT,   /* see C_* below                                         */
    T_PORT,      /* see PORT_* below                                      */
    T_FAR,       /* see FAR_* below                                       */
    T_PROMISE,   /* see PR_* below                                        */
    T_VAT,       /* see VAT_* below                                       */
    T_HALT,      /* see H_* below                                         */
    T_LARGE      /* an integer of more than 63 bits: f[0] = true if it is
                    below zero, f[1..] = its parts, integers of LIMB_BITS
                    bits, the least first and the last not 0. One that
                    would fit a small integer is never made              */
};
#define LIMB_BITS 30

static inline int obj_type(const Obj *o) { return (int)((o->hdr >> 8) & 0xFF); }
static inline size_t obj_size(const Obj *o) { return (size_t)(o->hdr >> 16); }
static inline int is_type(Value v, int t)
{
    return IS_PTR(v) && obj_type(OBJ(v)) == t;
}

/* Raw byte objects. */
static inline size_t bytes_len(const Obj *o) { return (size_t)o->f[0]; }
static inline char *bytes_ptr(Obj *o) { return (char *)&o->f[2]; }
/* Either kind of string: text or bytes. */
static inline int is_str(Value v)
{
    return is_type(v, T_STRING) || is_type(v, T_BYTES);
}
/* How many places it has: characters of a text, bytes of bytes. */
static inline size_t str_places(const Obj *o) { return (size_t)o->f[1]; }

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
    M_CACHES, /* inline caches: IC_WORDS words per send site. Until the
               * method first runs, the number of sites, or nil for none */
    M_INTENT, /* what the method is meant to do, as a string, or nil */
    M_ORIGIN, /* nil for code written by hand, else a symbol, or an array
                 of the symbol and what whoever made it noted */
    M_STATUS, /* nil, or a symbol such as #probation. One the VM reads:
                 an error that would leave a #provisional method is
                 offered to its receiver (catch_error) */
    M_EXAMPLES, /* nil, or an array of methods that must each answer true */
    M_NAMES,  /* nil, or the names of the arguments and temporaries, as
                 symbols in the order of their places in a context */
    M_SIZE
};
/* METHOD_UNWRITTEN: declared with `?`; it has a description and no body.
 * METHOD_PROTECTS: an error raised beneath a context running this method
 * ends there, and the method's first argument handles it (catch_error).
 * METHOD_CLOSED: not for a message from another vat. What is built in is
 * loaded so, and `_Open:` takes it away (outside_reach). */
enum {
    METHOD_BLOCK = 1,
    METHOD_UNWRITTEN = 2,
    METHOD_PROTECTS = 4,
    METHOD_CLOSED = 8
};

/*
 * Ports: handles on services the host provides. Skep code cannot make one,
 * so holding a port is what gives code the right to use it.
 */
enum { PORT_NAME, PORT_ID, PORT_SIZE };

/*
 * Far references: an object in another vat. A far reference cannot be sent
 * an ordinary message; an eventual send (`far <- message`) puts the message
 * in the other vat's mailbox and answers a promise. FAR_ID indexes the other
 * vat's export table.
 */
/* FAR_WEIGHT: how many times this vat has been handed the reference. When
 * the object dies the vat it points into is told that many are gone. */
enum { FAR_VAT, FAR_ID, FAR_WEIGHT, FAR_SIZE };

/*
 * A vat, as an object. Where a far reference lets its holder send messages
 * to one object, this lets its holder look at a whole vat and stop or end
 * it, so it is a separate thing and nobody gets one by being sent a far
 * reference. Like a port it is a plain token and is copied when sent.
 */
enum { VAT_ID, VAT_SIZE };

/*
 * Promises: the result of an eventual send, before and after it is known.
 * A pending promise keeps a list of waiters, in the order they arrived:
 * blocks to run, messages to pass on to the value, another vat to tell, a
 * local promise that takes the same outcome. Skep code cannot settle a
 * promise; only the turn that was started for it does.
 */
/* PR_KEY: for a promise made by a resolver, that resolver while the promise
 * is still its to settle; nil otherwise. */
enum { PR_STATE, PR_VALUE, PR_FIRST, PR_LAST, PR_KEY, PR_SIZE };
enum { PROMISE_PENDING, PROMISE_RESOLVED, PROMISE_BROKEN };
enum { W_NEXT, W_KIND, W_A, W_B, W_C, W_SIZE };
enum {
    W_REACT,   /* A block when resolved, B block when broken, C promise */
    W_MESSAGE, /* A selector, B arguments, C promise for the answer     */
    W_FORWARD, /* A vat, B the id that vat is waiting under             */
    W_FOLLOW,  /* A a promise here that takes the same outcome          */
    W_ARRIVED  /* as W_MESSAGE, for a message from another vat          */
};

/*
 * What a vat has still to do, in order: a linked list in its heap. Each
 * entry becomes one turn, except Q_SETTLE, which runs no code.
 */
enum {
    Q_NEXT,
    Q_KIND,
    Q_A,
    Q_B,
    Q_C,
    Q_PROMISE,   /* a promise in this vat for the turn's outcome, or nil */
    Q_REPLY_VAT, /* or the vat waiting for it, and the id it waits under */
    Q_REPLY_ID,
    Q_SIZE
};
enum {
    Q_SEND,  /* A receiver, B selector, C arguments */
    Q_REACT, /* A block, B the value to give it     */
    Q_SETTLE, /* A promise, B state, C value         */
    Q_ARRIVED /* as Q_SEND, for a message from another vat */
};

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
    C_OUTER, /* blocks: the context the block was created in. In a method
              * running notUnderstood:with: for the VM: an integer saying
              * what was trapped (interp.c, mark_handler) */
    C_HOME,  /* blocks: the method context a ^ returns from */
    C_DEPTH, /* distance from the bottom of the call chain */
    C_CACHES, /* the inline caches its sends use: the method's own, or for
               * a method shared between vats, this vat's caches for it */
    C_FIXED  /* arguments, then temporaries, then the evaluation stack */
};

/*
 * A halted turn: one that an error stopped in a vat that keeps such turns
 * (debug.c). It holds the turn's contexts as they stood, the error, and who
 * is still owed the turn's outcome. Skep code sees it as an object with the
 * behaviour of `traits halt` and cannot read or write these fields except
 * through primitives, which is what lets the numbers here be trusted.
 *
 * H_RETRY_PC and H_RETRY_SP put the top context back as it was before the
 * instruction that failed, or are -1 when that state is gone. While the
 * turn is halted its top context is kept in that state, so that what it is
 * about to do can be read from it. H_BASE and
 * H_NEXT say how to go on as if the failed expression had produced a
 * value: the value goes at stack index H_BASE and the context continues at
 * H_NEXT. H_BASE is -1 when there is no such way.
 *
 * H_OWED is an array of destinations, each an array of three: a promise of
 * this vat or nil, the vat to reply to, and the id it waits under.
 */
enum {
    H_MESSAGE,
    H_TRACE,
    H_SUMMARY,
    H_CONTEXT, /* the context that failed; nil once the turn has gone on */
    H_STATE,
    H_RETRY_PC,
    H_RETRY_SP,
    H_BASE,
    H_NEXT,
    H_OWED,
    H_REASON, /* HALT_BY_*: what stopped it */
    H_KIND,   /* the error's kind, a symbol */
    H_SIZE
};
enum { HALT_HALTED, HALT_RESUMED, HALT_ENDED };
enum { HALT_BY_ERROR, HALT_BY_HALT, HALT_BY_STEP, HALT_BY_PAUSE };
#define MAX_HALTED 8 /* per vat; with that many kept, a turn that fails ends */
/* Reply addresses that are not a vat: no one (a tell), a supervisor's own
 * handler, and the host. */
#define OWED_NOBODY (-1)
#define SUPERVISING (-2)
#define OWED_HOST (-3)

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

/* Words a context has beyond what its method's code can fill: two so that
 * a send can be turned, where it stands, into a call of notUnderstood:with:
 * or unwritten:with: (interp.c, trap), and one for the value an assignment
 * to a slot of self holds while its setter is sent. The compiler adds
 * them and the verifier counts on them. */
#define STACK_SLACK 3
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
int vat_refuse(Vat *v, Value *res);  /* the _Refuse:With: primitive */
int vat_instead(Vat *v, const char *sel, int argc);
int vat_eventual_send(Vat *v, Value *res);
int vat_eventual_tell(Vat *v, Value *res);
int vat_promise_when(Vat *v, Value *res);
/* An open attempt: what `Vat.attempt` leads to. */
enum {
    AT_OUTER, /* the attempt this one is inside, or nil */
    AT_BLOB,  /* the vat as it was when this one began: bytes */
    AT_PORTS, /* the ports it may ask: an array, or nil for none */
    AT_CTX,   /* the context that began it */
    AT_MSGS,  /* how many messages were held when it began */
    AT_NOTES, /* and how many notes of references */
    AT_SIZE
};
/* What a vat waits for when it is not a port: see run_one. */
enum { WAIT_ATTEMPT = -2, WAIT_UNDO = -3 };
int attempt_begin_prim(Vat *v, Value *res);
int attempt_undo_prim(Vat *v, Value *res);
int attempt_keep_prim(Vat *v, Value *res);
int attempt_refuses(Vat *v, const char *what);
int attempt_allows(Vat *v, Value port);
void attempt_forget(Vat *v);
int vat_start_prim(Vat *v, Value *res);
int vat_fork_prim(Vat *v, Value *res);
int vat_limit_prim(Vat *v, Value *res);
int resolver_promise_prim(Vat *v, Value *res);
int resolver_settle_prim(Vat *v, Value *res);
int vat_current_prim(Vat *v, Value *res);
int vat_all_prim(Vat *v, Value *res);
int vat_info_prim(Vat *v, Value *res);
int vat_stop_prim(Vat *v, Value *res);
int vat_resume_prim(Vat *v, Value *res);
int vat_end_prim(Vat *v, Value *res);
int vat_supervisor_prim(Vat *v, Value *res);
int vat_root_prim(Vat *v, Value *res);
int vat_started_prim(Vat *v, Value *res);
int vat_traits_prim(Vat *v, Value *res);
int vat_halts_prim(Vat *v, Value *res);
int vat_spare_prim(Vat *v, Value *res);
int vat_halted_prim(Vat *v, Value *res);
int halt_end_prim(Vat *v, Value *res);
/* crypt.c */
int crypt_x25519_prim(Vat *v, Value *res);
int crypt_blake2b_prim(Vat *v, Value *res);
int crypt_seal_prim(Vat *v, Value *res);
int crypt_open_prim(Vat *v, Value *res);
/* debug.c */
int ctx_sender_prim(Vat *v, Value *res);
int ctx_receiver_prim(Vat *v, Value *res);
int ctx_selector_prim(Vat *v, Value *res);
int ctx_is_block_prim(Vat *v, Value *res);
int ctx_source_prim(Vat *v, Value *res);
int ctx_names_prim(Vat *v, Value *res);
int ctx_arguments_prim(Vat *v, Value *res);
int ctx_local_prim(Vat *v, Value *res);
int ctx_set_local_prim(Vat *v, Value *res);
int ctx_finished_prim(Vat *v, Value *res);
int halt_info_prim(Vat *v, Value *res);
int halt_retry_prim(Vat *v, Value *res);
int halt_proceed_prim(Vat *v, Value *res);
int halt_restart_prim(Vat *v, Value *res);
int halt_return_prim(Vat *v, Value *res);
int halt_request_prim(Vat *v, Value *res);
int pause_prim(Vat *v, Value *res);
int halt_arm_prim(Vat *v, Value *res);
int ctx_pc_prim(Vat *v, Value *res);
int ctx_depth_prim(Vat *v, Value *res);
int ctx_code_prim(Vat *v, Value *res);
int ctx_literal_prim(Vat *v, Value *res);
int ctx_stack_prim(Vat *v, Value *res);
int opcodes_prim(Vat *v, Value *res);
void vat_build_trace(Vat *v);
Value array_without(Vat *v, Value array, Value item);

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
    WK_FAR,
    WK_PROMISE,
    WK_VAT,
    WK_ENVIRONMENT,
    WK_CONTEXT,
    WK_HALT,
    WK_ERROR_PROTO, /* (| parent* = traits error. message. trace. summary |) */
    WK_TRAITS,
    WK_EMPTY_MAP,
    WK_SYM_PRINTSTRING,
    WK_SYM_NOT_UNDERSTOOD, /* notUnderstood:with: */
    WK_SYM_UNWRITTEN,      /* unwritten:with:     */
    WK_SYM_FAILED,         /* failed:in:          */
    WK_SYM_ENDED,          /* ended:              */
    WK_TURN, /* the kernel method every delivered message starts in */
    WK_ARRIVED, /* the one that a message from another vat starts in when
                 * its receiver is not open to it, or nil before there is
                 * one */
    WK_ANSWER, /* the kernel method that answers its argument (debug.c) */
    WK_OUTPUT, /* where this vat's printing goes: an object that is sent
                  nextPutAll:, or nil for the host. Each vat's own, and
                  the one of these that Skep code changes */
    WK_SYM_PROVISIONAL,        /* #provisional, a method's status */
    WK_SYM_PROVISIONAL_FAILED, /* provisional:failedWith:because: */
    WK_LARGE,
    WK_BYTES,
    WK_COUNT
};

#define ROOT_STACK 512

/*
 * A message between vats. It holds no pointer into any heap: values travel
 * as bytes (wire.c), so the sender and the receiver never touch each
 * other's memory and each collects on its own.
 */
typedef struct Msg {
    struct Msg *next;
    int kind;       /* MSG_* */
    int from;       /* the sending vat */
    int to;         /* while it waits in the sender for its slice to end */
    int64_t target; /* MSG_SEND: an export of the receiver; otherwise the
                       id the receiver is waiting under */
    int64_t reply;  /* MSG_SEND: the id the sender waits under, or -1 */
    uint32_t memo;  /* how many shared objects the bytes define */
    size_t len;
    uint8_t data[];
} Msg;
enum {
    MSG_SEND,
    MSG_RESOLVE,
    MSG_BREAK,
    MSG_FAILED, /* to a supervisor: an error no one took, and whose it was */
    MSG_ENDED   /* to a supervisor: a vat it supervises has ended */
};

/*
 * A copy of a vat's memory taken just after it loaded the kernel. Every
 * later vat starts as this copy with its pointers moved to the new address,
 * so starting a vat compiles nothing and runs no code.
 */
typedef struct Template {
    uint8_t *bytes;
    void *block;      /* what was allocated; bytes lies inside it */
    size_t sealed;    /* how much of it the host was asked to seal */
    int64_t nmethods; /* methods in it that have send sites */
    size_t len;
    uintptr_t base; /* where the bytes were when they were copied */
    Value lobby;
    Value wk[WK_COUNT];
    Value *symtab;
    size_t symcap, symcount;
    int64_t epoch;
} Template;

struct SkepEnv {
    Template *kernel;
    int booted; /* the kernel came from a boot image, not from source */
    Vat **vats;
    int nvats, cap;
    int current; /* the vat whose turn is in progress, or -1 */
    int last;    /* the vat that ran most recently */
    int64_t nports;
    uint64_t messages; /* messages delivered between vats */
    uint64_t ends;     /* how many vats have ended */
    SkepConfig cfg;
    /*
     * The journal (journal.c). None of this is the environment's state, and
     * none of it is saved with it: it says where the host's record of
     * what entered the environment has got to.
     */
    int journaling;    /* entries are handed to the host */
    int replaying;     /* entries are being applied; none are written */
    int ran;           /* skep_env_run was called since the last entry */
    int ran_status;    /* what its last call answered */
    uint64_t ran_fuel; /* the fuel those calls used, together */
    /*
     * Threads (environment.c). Set only while skep_env_run is running the
     * environment on more than one thread, and, but for `threaded`, read and
     * written under the host's lock. Nothing here outlasts the call.
     */
    int threaded;      /* constant while any helper is at work */
    int64_t t_fuel;    /* what is left of the fuel the call was given */
    int t_stop;        /* every thread is to leave when its slice ends */
    int t_status;      /* why, if not for want of anything to do */
    int t_active;      /* how many vats are held */
    int t_helping;     /* the host's other threads have been asked in */
    int t_long;        /* there has been more to do than one thread does
                          in a slice: vats were ready when it ran out */
    int t_idle;        /* threads waiting for a vat with something to do */
    int t_lookers;     /* threads waiting to look at a vat that is held */
    /*
     * The order of a run on several threads, for the journal (environment.c,
     * "The order of a run"). Recording: `order` is what has been noted in
     * this call. Following: it is an entry's text, and `o_*` say which
     * moment is next, and whether the run has gone another way.
     */
    int recording, following, o_astray;
    uint8_t *order;
    size_t o_len, o_cap, o_pos;
    int o_kind;        /* the next moment: O_TAKE, O_LOOK, O_GIVE, O_OVER */
    int64_t o_vat;     /* the vat it is of; for O_TAKE, how many are taken */
    int64_t o_fuel;    /* what the slice is given, or has left */
    int o_open, o_most; /* threads with vats in hand: now, and at most */
    int o_width, o_waits; /* following: how many threads there are, and how
                             many wait for their turn with vats in hand */
    uint64_t o_takes;  /* how many times a thread took vats */
    /* The vats that may have something to do, in the order they came to:
     * two rings of their numbers. The first has those whose last slice
     * left them with nothing to do, which are taken first and several at
     * once; the second those that used their slice up. One that turns
     * out to have nothing to do is dropped when it is taken off. */
    struct {
        int *at;
        int head, count, cap;
    } ready[2];
};

#define ASSIGN_BITS 8
#define ASSIGNS (1 << ASSIGN_BITS)
#define ASSIGN_WAYS 4
/* The first of the places an assignment may be in. Which ones share them
 * depends on where a build has its symbols; with fewer places for each, what
 * a loop makes in turn would drive each other out in one build and not in the
 * next. */
#define ASSIGN_AT(map, setter)                                                 \
    ((size_t)(((uint64_t)((map) >> 3) * 31 + (uint64_t)((setter) >> 3)) *      \
                  UINT64_C(0x9E3779B97F4A7C15) >> (64 - ASSIGN_BITS)) &        \
     ~(size_t)(ASSIGN_WAYS - 1))

struct SkepVat {
    /*
     * What every send, primitive call and allocation touches. These come
     * first and stay together, so that adding a field anywhere below never
     * moves them: the interpreter's speed has turned out to depend on where
     * they fall. Add new fields at the end of the record, not here.
     */
    uint8_t *top, *limit; /* allocation: the next free byte, and the end */
    Value ctx;            /* the running context, or nil */
    int64_t epoch;        /* bumped whenever a cached lookup could go stale */
    int64_t pbase;        /* primitive call window: receiver at pbase, */
    int pargc;            /* arguments after it                        */
    int waiting;          /* the vat must leave the interpreter now */
    int shown;            /* the host has been told that this vat waits with
                             a request (SKEP_WAIT). Not in a saved image:
                             whoever loads one is a host that has not */
    Value prim_method;    /* wrapper method whose primitive is running, or nil */
    int nstack;
    int trapping;
    uint64_t send_count, ic_hits, instr_count, alloc_bytes;

    /* What the scheduler reads to decide whether this vat can run: kept
     * together so that looking over many vats touches little memory. */
    Value q_head, q_tail;   /* what this vat has still to do (Q_* entries) */
    Msg *in_head, *in_tail; /* the mailbox */
    int pending_error;
    int stopped, ending, ended; /* see below */
    uint64_t ends_seen; /* env->ends when the pending table was last checked */
    Env *env;

    /* heap: one semispace; the other is allocated only while collecting */
    uint8_t *space;
    uint8_t *to_top;
    size_t space_size, live_after_gc;
    int gc_stress, in_gc;
    /* Skep code has said this vat need not collect at every allocation
     * where the program says vats do (`aVat spare:`). Saved with it. */
    int spared;

    /* roots */
    Value result; /* result of the last completed turn */
    Value lobby;
    Value wk[WK_COUNT];
    Value stack[ROOT_STACK]; /* values C code needs kept alive */
    Value wait_request; /* what a waiting vat asked its port, or nil */
    Value wait_name;    /* and that port's name */
    Value held;         /* the host's last result, while another turn runs */
    /* What this vat shares with others and may not change: the environment's
     * copy of the kernel, if it does not have one of its own. Nothing in
     * there points into any vat's memory, and the collector neither
     * copies it nor looks inside. */
    uintptr_t shared_lo;
    size_t shared_len;
    /* A vat that may change the built-in objects shares them all the
     * same until it first does, and takes its own copy then
     * (vat_take_copy). own_to is where each shared object has gone,
     * while that copy is being made; own_retry says that the
     * instruction which asked for it is to be run again. */
    int may_own, in_run, own_retry;
    Value *own_to;
    /*
     * Threads (environment.c). `taken`: a thread holds this vat, and nobody
     * else may touch its memory. `resting`: its holder is waiting inside
     * a primitive to look at another vat, so this one may be looked at.
     * `end_asked`, `collect_asked`: another vat asked for it to be ended
     * or collected, which whoever holds it next does. `locked` counts how
     * often its holder has taken the environment's lock. `out_*`: what it has
     * sent in this slice, delivered when the slice ends. All but
     * `locked` and `out_*` are read and written under the lock, and none
     * outlasts skep_env_run.
     */
    int taken, resting, end_asked, collect_asked, locked;
    int queued;     /* it is in one of the environment's rings of ready vats */
    int spent;      /* its last slice ended for want of fuel: it is in the
                       middle of a long turn or of a long queue of them */
    /* What was in its mailbox when the slice it is in began, taken out
     * then in one go: `got_*` the messages, `gotref_*` the notes of
     * references, `ends_got` how many vats had ended. It is all the vat
     * is given of the others in that slice, and slice_read says it has
     * looked at it. What it did not come to is put back. */
    int slice_read;
    struct Msg *got_head, *got_tail;
    struct RefNote *gotref_head, *gotref_tail;
    uint64_t ends_got;
    uint64_t ended_at; /* the environment's `ends` when this one had ended */
    struct SkepVat *looked; /* the vat a primitive of its is looking at */
    struct SkepVat *lead;   /* the first of the vats its thread took with
                               it; of those, one is run at a time */
    struct Msg *out_head, *out_tail;
    struct RefNote *outref_head, *outref_tail;
    uint64_t msgs_read; /* not yet added to the environment's count */
    Value method_caches; /* this vat's inline caches for shared methods */
    Value exports;      /* objects other vats hold far references to */
    Value export_refs;  /* for each, how many references are out; -1 for
                           one that is never given up */
    /* The far references this vat holds, one object for each thing they
     * point to: a table the collector does not keep alive (wire.c). */
    Value *fars;
    size_t nfars, capfars;
    /* Changes to export_refs that other vats have asked for, in order
     * (environment.c, refs_post). Not a mailbox: it wakes nobody. */
    struct RefNote *refs_head, *refs_tail;
    Value pending;      /* promises waiting for an answer from another vat */
    Value turn_promise; /* the running turn's promise, or nil */
    Value turn_what;    /* its selector; true for a block; nil for none */
    int64_t nexports, pending_free;
    int turn_queued;    /* the running turn came from the queue */
    int turn_reply_vat;
    int64_t turn_reply_id;
    Value *symtab;
    size_t symcap, symcount;

    /* A waiting vat is an ordinary suspended vat plus its unanswered
     * request. The reply becomes the value of the send that asked. */
    int64_t wait_port;

    /*
     * Stopped: it starts no new turn until resumed. Ending: it asked to end
     * itself; `waiting` is set with it, which is what makes the interpreter
     * stop at once. Ended: its memory is gone; this record stays, because
     * far references and vat objects name it by number.
     */
    /* Limits, 0 for none. A turn may use turn_limit of fuel and is then
     * stopped. A vat that holds more than memory_limit bytes when a turn
     * ends takes no more turns, and its supervisor is told; a turn during
     * which it comes to hold twice that is stopped. */
    int64_t turn_limit, turn_used;
    int starter; /* the vat that started or copied this one, or -1 */
    size_t memory_limit;
    uint64_t memory_checked; /* alloc_bytes when it was last measured */
    uint64_t memory_due;     /* alloc_bytes when it is to be measured next
                              * within a turn; 0 when that is not known */
    int sup_vat;        /* who is told of errors no one took; -1 for the host */
    int64_t sup_id;     /* that object's export id in sup_vat */

    SkepHost host;
    uint64_t gc_count, yield_count, turn_count;
    int id;
    char err[512];
    char err_plain[512]; /* the same message with every value left out */
    char err_kind[32];   /* what sort of error it is, a symbol's name */
    char trace[2048];

    /*
     * Debugging (debug.c). A vat that halts keeps a turn an error stopped
     * instead of ending it. vat_run then leaves the turn's contexts in ctx
     * and sets `halting`; the scheduler makes the halted turn from them.
     * The fail_* fields describe the instruction that failed, for H_RETRY_*
     * and H_BASE, H_NEXT; whoever raises an error in vat_run sets them.
     */
    Value halted;      /* the halted turns, oldest first: an array, or nil */
    /*
     * The attempts that are open, the innermost first: an array of AT_*,
     * or nil (environment.c, "An attempt"). What the vat has sent since the
     * outermost began is kept here and goes out when that one is kept:
     * messages, and the counts of references that went with them or were
     * dropped. Both lists are saved with an environment.
     */
    Value attempt;
    struct Msg *held_head, *held_tail;
    struct RefNote *heldref_head, *heldref_tail;
    int64_t held_count, heldref_count;
    char *undo_why; /* why an attempt is being undone, until it is */
    size_t undo_len;
    Value turn_extra;  /* others the running turn's outcome is owed to */
    int halts;         /* keep a turn that fails */
    int halting;       /* ctx holds a failed turn to be kept */
    int halt_request;  /* the error is a halt (1) or a pause (2): no
                        * handler takes it */
    int halt_kind;     /* HALT_BY_*: why `halting` is set */
    /*
     * Stepping. A halted turn that goes on can be told to stop again: at
     * the first safepoint where the running context is no deeper than
     * step_depth. The scheduler does it by running the turn one unit of
     * fuel at a time, so the interpreter knows nothing of it. step_armed
     * is set between the asking and the going on.
     */
    int stepping, step_armed;
    int step_enter; /* leave the interpreter so that the scheduler can step */
    int64_t step_depth;
    int fail_dirty;    /* the failed send's operands were rearranged */
    int fail_set;      /* the four below are already right: leave them */
    int64_t fail_retry_pc, fail_retry_sp, fail_base, fail_next;

    /*
     * Assignments to a slot of the object's own, `n := n + 1`: which slot
     * it is follows from the object's map and the name, and is kept here,
     * since the instruction has no inline cache. Good while no shape has
     * changed (`epoch`, of all that is in it) and no object has moved:
     * whatever moves them empties it (assigns_forget).
     */
    struct {
        Value map[ASSIGNS], setter[ASSIGNS];
        uint16_t index[ASSIGNS];
        int64_t epoch;
    } assigns;
};

static inline void assigns_forget(Vat *v)
{
    memset(v->assigns.map, 0, sizeof v->assigns.map);
    v->assigns.epoch = v->epoch;
}

int64_t assigns_find(const Vat *v, Value map, Value setter);
void assigns_keep(Vat *v, Value map, Value setter, int64_t index);

/* Values held by C code across an allocation must live on this stack. */
void vat_push(Vat *v, Value x);
#define PUSH(x) vat_push(v, (x))
#define POPN(n) (v->nstack -= (n))
#define ST(i) (v->stack[v->nstack - 1 - (i)])

/* heap.c */
Obj *vat_alloc(Vat *v, int type, size_t nwords);        /* payload not set */
Obj *vat_alloc_values(Vat *v, int type, size_t nwords); /* payload = nil   */
void vat_gc(Vat *v, size_t need);
/* Collect, and take a space whose size follows from what is alive. */
void vat_settle(Vat *v);
size_t vat_settled_size(size_t live);
void vat_become(Vat *v, Value old, Value replacement);
void vat_fatal(const char *msg);
Template *vat_capture(Vat *v);                 /* collects first */
void vat_adopt(Vat *v, const Template *t);     /* into an empty heap */
void vat_take_copy(Vat *v);                    /* of what it shares */
void template_free(Template *t);

/* object.c */
Obj *bytes_alloc(Vat *v, int type, size_t len);
Value str_new(Vat *v, const char *s, size_t len);
Value bytes_new(Vat *v, const char *s, size_t len);
Obj *str_alloc(Vat *v, size_t len, size_t chars);
void str_filled(Obj *o);
size_t str_place(const Obj *o, size_t i);
size_t utf8_count(const char *s, size_t len);
size_t utf8_whole(const char *s, size_t len);
long utf8_code(const char *s, size_t *n);
void symtab_settle(Vat *v);
void symtab_take_shared(Vat *v);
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
int vat_lookup_assign(Vat *v, Value self, Value sel, Lookup *out);
/* Whether a message from another vat may name `sel` to `recv`: the order is
 * that of the symbols `_Reach:` answers (prims.c). */
enum { REACH_NONE, REACH_OPEN, REACH_PRIVATE, REACH_SLOT, REACH_CLOSED };
int outside_reach(Vat *v, Value recv, Value sel);
Value vat_behavior(Vat *v, Value x);
void vat_describe(Vat *v, Value x, char *buf, size_t n);

/* interp.c */
/* What a message begins with to say of what kind the error is; without it
 * the kind is "error" (SPEC.md, "Errors"). */
#define KIND(name) "\004" name "\005"
int vat_error(Vat *v, const char *fmt, ...);
int vat_start(Vat *v, Value method);

/* References between vats, counted so that an export nobody refers to any
 * more can be given up. See "Giving up exports" in SPEC.md. */
#define REF_PIN INT64_MIN
typedef struct RefNote {
    struct RefNote *next;
    int64_t id, delta;
    int vat; /* while it waits in the sender for its slice to end */
} RefNote;
Value far_make(Vat *v, int vat, int64_t id, int weight);
void fars_sweep(Vat *v);                 /* the collector, when it is done */
void fars_release(Vat *v);               /* a vat that is ending */
void refs_post(Vat *by, int vat, int64_t id, int64_t delta);
/* The environment's lock, for a thread that is running vat `v`. Nothing when
 * the environment runs on one thread. A primitive that looks at another vat
 * comes back from finding it with the lock held (environment.c, vat_of), and
 * the interpreter gives it up when the primitive is over. */
void vat_lock(Vat *v);
void vat_unlock(Vat *v);
/* The same at a moment whose place among those of other vats can be seen
 * afterwards: a journal has it written down, and a rerun waits for it. */
void vat_turn(Vat *v);
/* Around what is told to the host in a vat's name: what vats write and
 * report has an order as well, when there is a journal to keep it. */
void vat_says(Vat *v);
void vat_said(Vat *v);
void vat_looked(Vat *v);
void refs_apply(Vat *v);
int64_t exports_live(const Vat *v);
int vat_outside_refs_prim(Vat *v, Value *res);
int vat_collect_prim(Vat *v, Value *res);
int vat_keeps_turn(Vat *v);
int vat_over_memory(Vat *v);
/* Run this vat alone until its turn ends, it waits, or *fuel runs out. */
SkepStatus vat_run(Vat *v, int64_t *fuel);

/* vat.c */
/* `by` is the vat that asks for it, or NULL when the host does. */
Vat *vat_create_empty(Env *env, Vat *by); /* a record, no memory */
Vat *vat_create(Env *env, Vat *by, size_t heap_bytes, int owning, char *err,
                size_t errlen);
void vat_share(Vat *v, const Template *t);
void template_settle(Template *t);
size_t template_save(const Template *t, uint64_t stamp, void **out);
Template *template_load(const void *bytes, size_t n, uint64_t stamp);
uint64_t prims_stamp(uint64_t h);
uint64_t boot_stamp(void);
/* verify.c: whether the interpreter can run this method without harm; if
 * not, why. debug.c: how many bytes an instruction takes, 0 if there is
 * no such instruction. */
int method_verify(Vat *v, Value method, char *why, size_t whylen);
int method_finish(Vat *v, Value method, int trusted, char *why,
                  size_t whylen);
/* parts.c */
/* The parts of a method, an array (SPEC.md, A method as parts). */
enum {
    D_NAME,
    D_NARGS,
    D_NTEMPS,
    D_FLAGS,
    D_CODE,
    D_LITS,
    D_NAMES,
    D_SOURCE,
    D_INTENT,
    D_ORIGIN,
    D_STATUS,
    D_EXAMPLES,
    D_GIVEN, /* how many the maker gives */
    D_STACK = D_GIVEN,
    D_PRIM,
    D_SITES,
    D_SIZE
};
int method_parts_prim(Vat *v, Value *res);
int method_from_prim(Vat *v, Value *res);
int method_from_trusted_prim(Vat *v, Value *res);
Value method_of_kernel(Vat *v, Value parts);
/* load.c: the kernel, compiled before, put into a vat. */
int kernel_load(Vat *v, const char *text, size_t len);
int opcode_length(int op);
const char *opcode_name(int op);
int primitives_prim(Vat *v, Value *res);
/* snap.c: the environment as bytes, and a number for the state they hold. */
size_t snap_write(Env *env, uint64_t tag, void **bytes);
uint64_t snap_sum(const void *bytes, size_t len);
/* environment.c: skep_env_run, answering how much of the fuel is left. */
SkepStatus env_run(Env *env, int64_t *fuel);
/* Run a call again that was run on `width` threads, in the order it was
 * run in. NULL, or why that could not be done. */
const char *env_follow(Env *env, const char *order, size_t len, int width,
                         int status);
/* journal.c: an entry for the host, unless none is kept. */
enum {
    J_CHECK = 1, /* the state at this point: aux is its number */
    J_SEND,      /* a message the host sent: code is how many texts */
    J_PORT,      /* a port added: the text is its name, code its number */
    J_REPLY,     /* an answer to a waiting vat: code is the port, aux a */
    J_REPLY_ERROR, /*   number for the request it answers */
    J_ORDER,     /* a call on several threads: code is how it ended, vat how
                    many threads had vats in hand at once at most, aux how
                    often one took some, the text the order (environment.c) */
    J_KINDS
};
void journal_note(Env *env, int kind, int vat, int64_t code, uint64_t aux,
                  const void *text, size_t len);
uint64_t journal_sum(const void *bytes, size_t len);
int64_t journal_settings(const Env *env);
void fars_rebuild(Vat *v); /* after its memory has been read back */
/* snap.c: a vat's memory, copied into a vat that has none. */
int snap_copy_vat(Vat *from, Vat *to, Value *at);
/* snap.c: a vat as bytes that lie anywhere, and the vat as it was then. */
char *snap_checkpoint(Vat *v, size_t *n);
int snap_restore(Vat *v, const char *bytes, size_t n);

static inline int is_shared(const Vat *v, Value x)
{
    return (uintptr_t)x - v->shared_lo < v->shared_len;
}
int vat_frozen(Vat *v); /* raises the error for a change to a shared object */

/* M_CACHES of a method that is shared: which of them it is, from 1, and
 * how many send sites it has. Below 256 it is only a number of sites. */
#define SHARED_CACHES(number, sites) MK_INT(((int64_t)(number) << 8) | (sites))
void vat_destroy(Vat *v);

/*
 * wire.c: values as bytes, for crossing between vats.
 *
 * WIRE_MESSAGE is how arguments and answers travel: numbers, strings,
 * symbols, booleans, nil, ports and arrays are copied; everything else stays
 * where it is and arrives as a far reference to it.
 *
 * WIRE_COPY is how a new vat gets its first object: everything reachable is
 * copied, methods included, except that the kernel's own objects are named
 * instead, and blocks and promises still arrive as far references.
 */
typedef struct Wire {
    uint8_t *p;
    size_t n, cap;
    uint32_t memo;
    void *seen; /* objects already written, while encoding */
} Wire;
enum { WIRE_MESSAGE, WIRE_COPY };
/* Encode the value at ST(0), which stays there. Returns -1 with the vat's
 * error set if it cannot be sent. May allocate. */
int wire_encode(Vat *v, Wire *w, int mode);
void wire_array(Wire *w, uint32_t n);
void wire_text(Wire *w, int tag, const char *s, size_t len);
void wire_int(Wire *w, int64_t x);
void wire_free(Wire *w);
/* Decode into this vat. The result is not rooted. May allocate. */
Value wire_decode(Vat *v, const uint8_t *p, size_t len, uint32_t memo);
/* The id other vats use for an object of this one. May allocate. Expects
 * the object at ST(0), which stays there. */
int64_t vat_export(Vat *v);
Value vat_exported(const Vat *v, int64_t id);
/* Expects ST(0) = method and ST(1) = self; returns NULL with an error set. */
Obj *vat_new_context(Vat *v);

/* kernel_data.c (generated) */
extern const char skep_kernel[];
extern const size_t skep_kernel_len;

/* M_SOURCE is a string, nil, or, for a method of the embedded kernel, an
 * integer saying where in that text it is written: the place times 2 to
 * the 24th, and the length. method_source answers the text either way,
 * making the string when it has to. */
Value method_source(Vat *v, Value method);

#endif

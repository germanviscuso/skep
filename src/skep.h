/*
 * skep.h - public embedding API for the Skep virtual machine.
 *
 * The VM core is plain C99 with no dependency beyond the C library. Everything
 * the VM needs from its surroundings arrives through SkepHost, so the same core
 * runs under a terminal, inside another program, or on a board with no OS
 * services to speak of.
 */
#ifndef SKEP_H
#define SKEP_H

#include <stddef.h>
#include <stdint.h>

typedef struct SkepVat SkepVat;
typedef struct SkepEnv SkepEnv;

/* Services the host provides to a vat. */
typedef struct SkepHost {
    void (*write)(void *ud, const char *buf, size_t len); /* text output sink */
    /*
     * An error has nowhere left to go: it ended a turn nobody was waiting
     * for, or broke a promise nobody had asked to hear about, in a vat that
     * has no supervisor. `vat` is the vat's number. `is_result` is set when
     * the promise is the value of the statement the host last ran, which a
     * host that shows results will show anyway. May be NULL.
     */
    void (*unhandled)(void *ud, int vat, const char *message,
                      const char *trace, int is_result);
    /*
     * An error stopped a turn in a vat that halts, and the turn has been
     * kept for a debugger. `host_turn` is set when it was a turn the host
     * started, whose error skep_env_run is about to return. `stepped` is
     * set when it is not an error at all: the turn was being stepped and
     * has reached the place it was to stop at. May be NULL.
     */
    void (*halted)(void *ud, int vat, const char *message, const char *trace,
                   int host_turn, int stepped);
    /*
     * The memory from `mem`, `len` bytes of it, holds what the vats of
     * this environment share and none of them may change. A host that can make
     * memory read-only does so when `on` is set, so that a mistake in the
     * VM stops at once instead of reaching other vats, and undoes it when
     * `on` is clear. Both are multiples of 65536. May be NULL.
     */
    void (*seal)(void *ud, void *mem, size_t len, int on);
    /*
     * The journal: whole entries, each to be put after the ones before,
     * where they will still be if the program stops without warning. An
     * entry is handed over before what it records takes effect. Nothing
     * is handed over until skep_journal_begin. May be NULL.
     */
    void (*journal)(void *ud, const void *bytes, size_t len);
    /*
     * Threads. The VM has none and no locks: a host that wants an environment
     * run on more than one thread lends them here, all six or none, and
     * sets SkepConfig.threads. They are used only inside skep_env_run,
     * which comes back with every helper at rest, so whatever else is
     * done with an environment is done on the thread that does it now.
     *
     * lock, unlock: one lock for the environment. Not taken twice by a thread.
     * wait: called with the lock held. Give it up, sleep until wake, take
     *       it again, come back. Coming back early is allowed.
     * wake: wake every thread that is in wait.
     * helpers: have each other thread the host keeps call work(arg),
     *       once, beside the calling thread, and come back at once with
     *       how many there are.
     * rest: come back when every one of them has returned from work.
     *
     * write, unhandled and halted are then called from any of those
     * threads, one at a time for each vat but not for the environment; when a
     * journal is kept or followed, with the lock held, so one at a time.
     */
    void (*lock)(void *ud);
    void (*unlock)(void *ud);
    void (*wait)(void *ud);
    void (*wake)(void *ud);
    int (*helpers)(void *ud, void (*work)(void *arg), void *arg);
    void (*rest)(void *ud);
    void *ud;
} SkepHost;

typedef struct SkepConfig {
    size_t heap_bytes; /* initial heap size; 0 selects the default */
    /*
     * For testing the VM. 1: every vat collects at every allocation, but
     * for a vat that Skep code has spared (`aVat spare:`). 2: the first
     * vat does so while the built-in objects are made as well, which is
     * where the bootstrap is tested and takes long: once is enough for
     * that, where a suite starts the program a thousand times.
     */
    int gc_stress;
    /*
     * Which methods are checked before the interpreter may run them
     * (src/verify.c): that they cannot make it read or write where it
     * should not. 0: those made of parts nobody vouches for: what is
     * typed at a prompt or written by a model. 1: the kernel's and a
     * file's as well. -1: none, for when the checking itself is in the
     * way.
     */
    int verify;
    /*
     * How many threads may run the environment's vats at once, counting the
     * one that calls skep_env_run. 0 or 1: one, and then the order of
     * turns is the same on every run. More needs the host's threads
     * (SkepHost.lock and the rest). `slice` is how much fuel a thread runs a vat for before it
     * lets others have it; 0 selects the default.
     */
    int threads;
    int64_t slice;
    SkepHost host;
    /*
     * A boot image: the built-in objects as skep_boot_image wrote them.
     * An environment starts from it if it was written by this same VM. The
     * bytes are only read, and only during skep_env_new.
     */
    const void *boot;
    size_t boot_len;
    /*
     * The kernel, compiled before: what tools/kernel.skep wrote. Without a
     * boot image the built-in objects are made from it, which takes some
     * twenty times longer. One of the two there has to be: the VM has no
     * compiler, it is part of the kernel. It too is read only during
     * skep_env_new.
     */
    const char *kernel;
    size_t kernel_len;
} SkepConfig;

typedef enum {
    SKEP_DONE,  /* nothing is left to do; the last result is available */
    SKEP_YIELD, /* fuel ran out; call skep_env_run again to continue */
    SKEP_ERROR, /* the host's turn was aborted; see skep_error, skep_trace */
    SKEP_WAIT   /* nothing can run until a port is answered */
} SkepStatus;

typedef struct SkepStats {
    uint64_t gc_count;
    uint64_t sends;      /* message sends executed */
    uint64_t cache_hits; /* sends answered by an inline cache */
    uint64_t instructions;
    uint64_t yields;
    uint64_t allocated_bytes;
    size_t heap_used;
    size_t heap_size;
    uint64_t vats;     /* vats in the environment */
    uint64_t turns;    /* turns started from a vat's queue */
    uint64_t messages; /* messages delivered from one vat to another */
} SkepStats;

/*
 * An environment is a set of vats. Each vat has its own heap and runs one turn
 * at a time; vats affect each other only by sending messages. The environment
 * starts with one vat, the main vat, which is the one the host compiles code
 * into. Skep code starts the others.
 *
 * Returns NULL on failure with a message in err (if err is not NULL).
 */
SkepEnv *skep_env_new(const SkepConfig *cfg, char *err, size_t errlen);

/* The built-in objects of an environment, as bytes that SkepConfig.boot takes.
 * Sets *bytes to memory the caller frees and answers its length. */
size_t skep_boot_image(SkepEnv *env, void **bytes);
/* Whether the environment started from the boot image it was given. */
int skep_env_booted(const SkepEnv *env);

/*
 * A running environment as bytes, and back. To be called between calls of
 * skep_env_run, never from inside one. Everything of the environment is
 * written, and a turn that is part of the way through (waiting for a
 * port, halted, stopped) is written as it stands; nothing of the host is.
 * `tag` is a number of the host's own that comes back from
 * skep_env_restore.
 *
 * skep_env_save sets *bytes to memory the caller frees and answers its
 * length, or 0 if the environment cannot be saved now.
 *
 * skep_env_restore replaces the vats of `env` with the saved ones. It
 * takes only what a program with the same built-in objects saved, and
 * checks the shape of what it reads, not that it makes sense: a saved
 * image is to be trusted as much as a program is. When it answers 0 the
 * environment may have lost its vats, and is good only for skep_env_free.
 * Ports keep their numbers: find them again with skep_port_find. A vat
 * that was waiting for a port is waiting still, and its request can be
 * read again with skep_request.
 */
size_t skep_env_save(SkepEnv *env, uint64_t tag, void **bytes);
int skep_env_restore(SkepEnv *env, const void *bytes, size_t len,
                       uint64_t *tag, char *err, size_t errlen);
/*
 * The journal: everything that enters the environment from outside, in order.
 * That is what the host does to it: statements compiled into a vat,
 * answers to ports, ports added. What
 * the environment does by itself follows from those, so a saved image and the
 * journal kept since are the environment at any later entry.
 *
 * skep_journal_begin starts one: from here on the host's `journal`
 * function is handed entries, the first of which holds a number for the
 * state the environment is in now. skep_env_save adds such an entry too.
 * Taking that number collects every vat. Answers 0 if there is no
 * `journal` function or the environment cannot be saved at this point.
 *
 * skep_journal_replay applies a journal to the environment: it finds the last
 * entry that holds the number of the state the environment is in now, and from
 * there runs the environment to where each entry was made and puts in what the
 * entry holds. `until` is the number of the last entry to apply, counted
 * from 1 at the start of the bytes, or 0 for all. What the environment writes
 * while it is replayed goes to the host's `write` as it did the first
 * time. It answers how many entries it applied, or -1 with a message: the
 * bytes are not a journal, they do not go on from this state, or the
 * environment went another way than the journal says, which leaves it part of
 * the way and good only for skep_env_free. *whole is set to the length of the
 * entries that are complete, which is less than `len` when the last one
 * was cut short. Replay hands nothing to `journal`; call skep_journal_begin
 * afterwards to go on keeping one.
 *
 * The environment comes to the same bytes (skep_env_save) only under the same
 * SkepConfig, since that decides when its collector runs. It comes to the
 * same answers under any.
 */
int skep_journal_begin(SkepEnv *env);
long skep_journal_replay(SkepEnv *env, const void *bytes, size_t len,
                         long until, size_t *whole, char *err, size_t errlen);

/* One entry of a journal, for a host that wants to show one. */
typedef struct SkepJournalEntry {
    int kind;      /* see skep_journal_kind */
    int vat;       /* the vat it went into. order: how many threads the
                    * call was run on, at most; a rerun needs as many */
    int64_t code;  /* a port's number, or how many texts were sent, or, order:
                    * how the call did, a SkepStatus */
    int ran;       /* the environment ran between the entry before and this one */
    int status;    /* how that run ended: a SkepStatus */
    uint64_t fuel; /* and the fuel it used */
    uint64_t sum;  /* check: the state's number. reply: the request's.
                    * order: how many times a thread took vats to run */
    const char *text; /* a message and its texts, an answer, a port's name */
    size_t len;
} SkepJournalEntry;
/* The entry at *pos, which is moved past it. 0 at the end of the whole
 * entries. `text` points into `bytes`. */
int skep_journal_next(const void *bytes, size_t len, size_t *pos,
                      SkepJournalEntry *entry);
/* "check", "send", "port", "reply", "error", "order". */
const char *skep_journal_kind(int kind);

/* The vat with this number, or NULL; and the number of a vat. */
SkepVat *skep_env_vat(SkepEnv *env, int id);
int skep_vat_id(const SkepVat *vat);
/* The number of the port the top level of `vat` holds under `name`, or 0. */
int skep_port_find(SkepVat *vat, const char *name);
void skep_env_free(SkepEnv *env);
SkepVat *skep_env_main(SkepEnv *env);

/*
 * Have the main vat's next turn send `selector` to `traits host`, with the
 * top level and then the texts as its arguments: how a host has anything
 * done in an environment (kernel/host.skep says what there is). A selector
 * takes one argument more than there are texts: "run:how:" and one text.
 * Answers 0, with the reason in skep_error, if nothing there understands it.
 * Then skep_env_run runs it.
 */
int skep_send(SkepVat *vat, const char *selector, const char *const *texts,
              size_t n);

/*
 * Run the environment: the prepared turn, then every turn it leads to in any
 * vat, until nothing is left to do. One unit of fuel is spent at each
 * safepoint (a message send or a loop back-edge) and at the start of each
 * turn.
 *
 *   SKEP_YIELD  the fuel is spent. Call again.
 *   SKEP_WAIT   a vat waits for a port and it is time the host answered:
 *               every other vat that could run has had a go since it
 *               asked, or nothing else can run at all. Answer each vat
 *               the environment names (skep_env_waiting_after, skep_request,
 *               skep_reply) and call again. One that cannot be answered
 *               yet may be left waiting: the others run, and the environment
 *               says SKEP_WAIT on its account again only when nothing
 *               else can go on (skep_env_idle).
 *   SKEP_ERROR  the turn the host prepared ended in an error. Other vats
 *               may still have work: call again.
 *   SKEP_DONE   everything is idle.
 *
 * An error in any other turn is not reported here. It breaks the promise
 * that stands for that turn's answer.
 */
SkepStatus skep_env_run(SkepEnv *env, int64_t fuel);

/* A vat with an unanswered request, or NULL. */
SkepVat *skep_env_waiting(SkepEnv *env);

/* Whether nothing in the environment can go on until a request is answered (or
 * for good, if nobody waits). */
int skep_env_idle(SkepEnv *env);

/* The next such vat after `after` in the environment's order, or the first
 * when `after` is NULL; NULL when there is none. For a host that cannot answer
 * every request at once (one that waits for a socket, say) and so has to
 * go past a vat it leaves waiting. */
SkepVat *skep_env_waiting_after(SkepEnv *env, SkepVat *after);

/*
 * Ports. A port is the only way code inside a vat can reach anything outside
 * it. The host creates one and puts it in the lobby of the main vat under
 * `name`; from there it has to be handed on explicitly, since methods cannot
 * see the lobby. Returns the port's number, or -1 if the name is not usable.
 * A port handed to another vat keeps its number.
 *
 * When code asks a port, its vat waits. The host reads the request, answers
 * with skep_reply or skep_reply_error, and runs the environment again; the
 * turn continues at the send that asked. The request text is valid only until
 * the vat is replied to.
 *
 * One name means something to the VM: who holds the port SKEP_ENVIRONMENT_PORT
 * can list every vat of the environment, and who has a vat has all that is in
 * it. Hand it to whoever is to rule the whole, and to nobody else.
 */
#define SKEP_ENVIRONMENT_PORT "environmentPort"
int skep_port_add(SkepVat *vat, const char *name);
int skep_request(SkepVat *vat, int *port, const char **text, size_t *len);
void skep_reply(SkepVat *vat, const char *text, size_t len);
void skep_reply_error(SkepVat *vat, const char *message);

/* The error that ended the main vat's last turn. */
const char *skep_error(SkepVat *vat);
const char *skep_trace(SkepVat *vat);
void skep_env_stats(SkepEnv *env, SkepStats *out);

#endif

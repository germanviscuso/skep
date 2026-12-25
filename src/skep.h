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

/* Services the host provides to a vat. */
typedef struct SkepHost {
    void (*write)(void *ud, const char *buf, size_t len); /* text output sink */
    void *ud;
} SkepHost;

typedef struct SkepConfig {
    size_t heap_bytes; /* initial heap size; 0 selects the default */
    int gc_stress;     /* collect on every allocation (for testing the VM) */
    SkepHost host;
} SkepConfig;

typedef enum {
    SKEP_DONE,  /* the turn ran to completion; a result is available */
    SKEP_YIELD, /* fuel ran out; call skep_run again to continue */
    SKEP_ERROR, /* the turn was aborted; see skep_error and skep_trace */
    SKEP_WAIT   /* the vat asked a port for something; see skep_request */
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
} SkepStats;

/* Create a vat and load the prelude. Returns NULL on failure with a message
 * in err (if err is not NULL). */
SkepVat *skep_vat_new(const SkepConfig *cfg, char *err, size_t errlen);
void skep_vat_free(SkepVat *vat);

/* Compile the next top-level statement of src, starting at *pos, and prepare
 * it to run. Returns 1 when a statement is ready, 0 at end of input, -1 on a
 * compile error. *pos is advanced past whatever was consumed. */
int skep_compile_next(SkepVat *vat, const char *src, size_t len, size_t *pos);

/* Run the prepared turn until it finishes or `fuel` is used up. One unit of
 * fuel is spent at each safepoint: a message send or a loop back-edge. */
SkepStatus skep_run(SkepVat *vat, int64_t fuel);

/* Prepare a turn that sends printString to the last result. Follow it with
 * skep_run, then read the text with skep_result_text. */
SkepStatus skep_begin_print(SkepVat *vat);

/* Replace the last result by a plain description of it that runs no Skep
 * code: slot names for an object. For when its printString has failed. */
void skep_describe_result(SkepVat *vat);

/* The last result as text, or NULL if it is not a string. The pointer is
 * valid only until the vat runs again. */
const char *skep_result_text(SkepVat *vat, size_t *len);

/*
 * Ports. A port is the only way code inside a vat can reach anything outside
 * it. The host creates one and puts it in the lobby under `name`; from there
 * it has to be handed on explicitly, since methods cannot see the lobby.
 * Returns the port's number, or -1 if the name is not usable.
 *
 * When code asks a port, skep_run returns SKEP_WAIT. The host reads the
 * request, answers with skep_reply or skep_reply_error, and calls skep_run
 * again; the turn continues at the send that asked. The request text is
 * valid only until the vat is replied to.
 */
int skep_port_add(SkepVat *vat, const char *name);
int skep_request(SkepVat *vat, int *port, const char **text, size_t *len);
void skep_reply(SkepVat *vat, const char *text, size_t len);
void skep_reply_error(SkepVat *vat, const char *message);

const char *skep_error(SkepVat *vat);
const char *skep_trace(SkepVat *vat);
void skep_stats(SkepVat *vat, SkepStats *out);

#endif

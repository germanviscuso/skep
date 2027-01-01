/*
 * journal.c - what entered the environment, written down, and put in again.
 *
 * An environment changes for two reasons: its own code runs, and something
 * comes in from outside. The first follows from the environment alone
 * (invariant 5). The second is all a journal has to hold: the messages
 * the host sent, the answers it gave to ports, the ports it
 * added. A saved image and the journal kept since are then the environment as
 * it was after any of those entries, and a program that stopped without
 * warning has lost only what it had not yet been given.
 *
 * Where an entry falls is told by fuel, which is spent at the same places
 * however a run is cut up: each entry says how much the environment used since
 * the entry before, and how the last call of skep_env_run ended. Running
 * with exactly that much fuel stops at exactly that place. On several
 * threads fuel does not say enough, and the order in which the threads
 * did what others can see is an entry of its own, made as each call of
 * skep_env_run ends (environment.c, "The order of a run").
 *
 * A check entry holds a number for the whole state: that of the file
 * skep_env_save would write (snap.c), where one state is one file. The
 * journal starts with one, skep_env_save adds one, and replay stops if
 * the environment is not where the journal says it was. Taking that number
 * collects every vat and settles its size (heap.c), so replay does the
 * same at the same place, and the collector runs at the same moments from
 * there on.
 *
 * Nothing here reads or writes a file: entries go to the host as bytes
 * and come back from it as bytes.
 */
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define J_MARK 0x4a504b53u /* "SKPJ", read as bytes */
#define J_HEAD 6           /* words before an entry's text */

uint64_t journal_sum(const void *bytes, size_t len)
{
    uint64_t h = 1469598103934665603u;
    for (size_t i = 0; i < len; i++)
        h = (h ^ ((const uint8_t *)bytes)[i]) * 1099511628211u;
    return h;
}

void journal_note(Env *env, int kind, int vat, int64_t code, uint64_t aux,
                  const void *text, size_t len)
{
    if (!env->journaling || env->replaying || !env->cfg.host.journal)
        return;
    size_t padded = (len + 7) & ~(size_t)7;
    size_t n = 8 * J_HEAD + padded;
    uint8_t *b = calloc(1, n);
    if (!b)
        vat_fatal("out of memory");
    uint64_t head[J_HEAD] = {
        (uint64_t)J_MARK | (uint64_t)kind << 32 |
            (uint64_t)(env->ran ? 1 + env->ran_status : 0) << 40,
        (uint64_t)(uint32_t)vat,
        (uint64_t)code,
        env->ran_fuel,
        aux,
        len,
    };
    memcpy(b, head, sizeof head);
    if (len)
        memcpy(b + sizeof head, text, len);
    env->cfg.host.journal(env->cfg.host.ud, b, n);
    free(b);
    env->ran = 0;
    env->ran_fuel = 0;
}

int skep_journal_next(const void *bytes, size_t len, size_t *pos,
                      SkepJournalEntry *e)
{
    uint64_t head[J_HEAD];
    if (*pos > len || len - *pos < sizeof head)
        return 0;
    memcpy(head, (const uint8_t *)bytes + *pos, sizeof head);
    int kind = (int)(head[0] >> 32 & 0xff), ran = (int)(head[0] >> 40 & 0xff);
    size_t room = len - *pos - sizeof head;
    if ((uint32_t)head[0] != J_MARK || kind < J_CHECK || kind >= J_KINDS ||
        ran > 1 + SKEP_WAIT || head[0] >> 48 || head[5] > room ||
        ((head[5] + 7) & ~(uint64_t)7) > room)
        return 0;
    e->kind = kind;
    e->ran = ran != 0;
    e->status = ran ? ran - 1 : 0;
    e->vat = (int)(uint32_t)head[1];
    e->code = (int64_t)head[2];
    e->fuel = head[3];
    e->sum = head[4];
    e->len = (size_t)head[5];
    e->text = (const char *)bytes + *pos + sizeof head;
    *pos += sizeof head + ((e->len + 7) & ~(size_t)7);
    return 1;
}

const char *skep_journal_kind(int kind)
{
    static const char *const names[J_KINDS] = {
        "", "check", "send", "port", "reply", "error", "order",
    };
    return kind >= J_CHECK && kind < J_KINDS ? names[kind] : "";
}

/* What decides when the collector runs, besides the environment itself. A
 * check entry carries it, so that a journal replayed under other settings is
 * turned away with the reason, and not at the first check that fails. */
int64_t journal_settings(const Env *env)
{
    return (int64_t)(env->cfg.heap_bytes << 2 | (env->cfg.gc_stress & 3));
}

/* The number of the state the environment is in now. Taking it collects every
 * vat, as saving does. 0 if the environment cannot be saved here. */
static int state_sum(Env *env, uint64_t *sum)
{
    void *bytes;
    size_t n = snap_write(env, 0, &bytes);
    if (!n)
        return 0;
    *sum = snap_sum(bytes, n);
    free(bytes);
    return 1;
}

int skep_journal_begin(SkepEnv *env)
{
    uint64_t sum;
    if (!env->cfg.host.journal || !state_sum(env, &sum))
        return 0;
    env->journaling = 1;
    env->ran = 0;
    env->ran_fuel = 0;
    journal_note(env, J_CHECK, 0, journal_settings(env), sum, NULL, 0);
    return 1;
}

/* Run the environment to where it was when the entry was made. */
static const char *run_to(Env *env, const SkepJournalEntry *e)
{
    if (!e->ran)
        return NULL;
    uint64_t used = 0;
    for (int still = 0;;) {
        int64_t left = (int64_t)(e->fuel - used);
        SkepStatus st = env_run(env, &left);
        uint64_t spent = e->fuel - used - (uint64_t)left;
        used += spent;
        if (used == e->fuel && (int)st == e->status)
            return NULL;
        /* An error in a turn of the host's comes back at once, with more
         * to do after it; so may fuel that was only just enough; and so
         * does the environment when it tells the host of a vat that asked a
         * port, which the host of the run that was journalled left
         * waiting while the others went on (a vat at a socket). Anything
         * else that is not the place we are going to is another run. */
        if (st == SKEP_DONE || (st == SKEP_WAIT && skep_env_idle(env)))
            return "the environment came to rest somewhere else";
        /* It tells of each vat that waits once, and of all of them once
         * more when nothing else can run. */
        still = spent ? 0 : still + 1;
        if (still > env->nvats + 2)
            return "the environment needs more fuel than it used";
    }
}

static const char *apply(Env *env, const SkepJournalEntry *e)
{
    if (e->kind == J_CHECK) {
        uint64_t sum;
        if (e->code != journal_settings(env))
            return "it was kept under other settings of the collector";
        if (!state_sum(env, &sum) || sum != e->sum)
            return "the environment is not in the state written down";
        return NULL;
    }
    if (e->kind == J_ORDER)
        return env_follow(env, e->text, e->len, e->vat, (int)e->code);
    if (e->vat < 0 || e->vat >= env->nvats || env->vats[e->vat]->ended)
        return "it is for a vat that is not there";
    Vat *v = env->vats[e->vat];
    switch (e->kind) {
    case J_SEND: {
        /* The selector and the texts, each with a byte 0 after it. */
        const char *texts[8], *at = e->text, *end = e->text + e->len;
        size_t n = 0;
        if (e->code < 0 || e->code > 7 || !e->len || end[-1])
            return "a message was not written down whole";
        while (at < end && n <= (size_t)e->code) {
            texts[n++] = at;
            at += strlen(at) + 1;
        }
        if (at != end || n != (size_t)e->code + 1 ||
            !skep_send(v, texts[0], texts + 1, n - 1))
            return "a message could not be sent as it was";
        return NULL;
    }
    case J_PORT: {
        char name[80];
        if (e->len >= sizeof name)
            return "a port has no usable name";
        memcpy(name, e->text, e->len);
        name[e->len] = 0;
        if (skep_port_add(v, name) != (int)e->code)
            return "a port got another number";
        return NULL;
    }
    case J_REPLY:
    case J_REPLY_ERROR: {
        if (!v->waiting || v->wait_port != e->code)
            return "an answer is for a vat that has not asked";
        Obj *asked = OBJ(v->wait_request);
        if (journal_sum(bytes_ptr(asked), bytes_len(asked)) != e->sum)
            return "an answer is to another question than was asked";
        if (e->kind == J_REPLY) {
            skep_reply(v, e->text, e->len);
        } else {
            char *message = malloc(e->len + 1);
            if (!message)
                vat_fatal("out of memory");
            memcpy(message, e->text, e->len);
            message[e->len] = 0;
            skep_reply_error(v, message);
            free(message);
        }
        return NULL;
    }
    }
    return "an entry of a kind that is not known";
}

long skep_journal_replay(SkepEnv *env, const void *bytes, size_t len,
                         long until, size_t *whole, char *err, size_t errlen)
{
    SkepJournalEntry e;
    uint64_t now;
    size_t pos = 0, start = 0;
    long count = 0, first = -1;
    int64_t settings = 0;
    if (whole)
        *whole = 0;
    if (!state_sum(env, &now)) {
        snprintf(err, errlen, "the environment cannot be replayed into here");
        return -1;
    }
    /* It goes on from the last place the journal saw this very state. */
    while (skep_journal_next(bytes, len, &pos, &e)) {
        count++;
        if (e.kind == J_CHECK && e.sum == now) {
            first = count;
            start = pos;
            settings = e.code;
        }
    }
    if (whole)
        *whole = pos;
    if (count == 0) {
        snprintf(err, errlen, "that is not a journal");
        return -1;
    }
    if (first < 0) {
        snprintf(err, errlen, "the journal does not go on from this environment");
        return -1;
    }
    if (settings != journal_settings(env)) {
        snprintf(err, errlen, "the journal was kept under other settings of "
                              "the collector (heap size, collecting at "
                              "every allocation)");
        return -1;
    }
    long applied = 0;
    const char *why = NULL;
    env->replaying = 1;
    pos = start;
    for (count = first + 1; (until <= 0 || count <= until) &&
                            skep_journal_next(bytes, len, &pos, &e);
         count++) {
        why = run_to(env, &e);
        if (!why)
            why = apply(env, &e);
        if (why)
            break;
        applied++;
    }
    env->replaying = 0;
    if (why) {
        snprintf(err, errlen, "at entry %ld the environment and the journal part "
                              "ways: %s", count, why);
        return -1;
    }
    return applied;
}

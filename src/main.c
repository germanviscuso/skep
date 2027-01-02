/*
 * main.c - the command-line host: a REPL and a file runner.
 *
 * This file is the only place that talks to the operating system. It runs
 * the environment in slices of fuel and answers the requests its vats make.
 *
 * It is also the only file that needs more than C99: starting a driver
 * process uses POSIX pipes, editing a line at the prompt uses the POSIX
 * terminal interface, and running the environment on several threads uses
 * POSIX threads. A host without any of them can leave them out and still
 * answer ports from a recording or from its own code, on one thread.
 */
#define _POSIX_C_SOURCE 200809L
/* With that alone a Mac's headers leave out how to look whether the other
 * end of a connection is still there (socket_care). */
#define _DARWIN_C_SOURCE

#include "skep.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static void host_write(void *ud, const char *buf, size_t len)
{
    (void)ud;
    fwrite(buf, 1, len, stdout);
}

/* ----------------------------------------------------------------- threads */

/*
 * What the VM is lent to run an environment on several threads (SkepHost in
 * skep.h): one lock with a way to wait on it, and a pool of helper
 * threads, made the first time there is work for them and kept until the
 * program ends. Between two calls of `helpers` they sleep.
 */
#define MOST_THREADS 64

static struct {
    pthread_mutex_t lock; /* the environment's */
    pthread_cond_t woken;
    pthread_mutex_t own;  /* the pool's: all below */
    pthread_cond_t start, done;
    pthread_t *threads;
    int wanted;           /* helpers to keep: --threads less one */
    int made;
    void (*work)(void *);
    void *arg;
    unsigned long round;  /* raised for each call of helpers */
    int busy;             /* helpers that have not come back from work */
    int quit;
    pthread_mutex_t say;  /* one thread at a time reports to the terminal */
} pool = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER,
          PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER,
          PTHREAD_COND_INITIALIZER, NULL, 0, 0, NULL, NULL, 0, 0, 0,
          PTHREAD_MUTEX_INITIALIZER};

static void host_lock(void *ud) { (void)ud; pthread_mutex_lock(&pool.lock); }
static void host_unlock(void *ud) { (void)ud; pthread_mutex_unlock(&pool.lock); }
static void host_wait(void *ud)
{
    (void)ud;
    pthread_cond_wait(&pool.woken, &pool.lock);
}
static void host_wake(void *ud)
{
    (void)ud;
    pthread_cond_broadcast(&pool.woken);
}

static void *helper_main(void *unused)
{
    unsigned long seen = 0;
    (void)unused;
    pthread_mutex_lock(&pool.own);
    for (;;) {
        while (!pool.quit && pool.round == seen)
            pthread_cond_wait(&pool.start, &pool.own);
        if (pool.quit)
            break;
        seen = pool.round;
        void (*work)(void *) = pool.work;
        void *arg = pool.arg;
        pthread_mutex_unlock(&pool.own);
        work(arg);
        pthread_mutex_lock(&pool.own);
        if (--pool.busy == 0)
            pthread_cond_broadcast(&pool.done);
    }
    pthread_mutex_unlock(&pool.own);
    return NULL;
}

static int host_helpers(void *ud, void (*work)(void *), void *arg)
{
    (void)ud;
    pthread_mutex_lock(&pool.own);
    if (!pool.threads && pool.wanted > 0) {
        pool.threads = calloc((size_t)pool.wanted, sizeof *pool.threads);
        while (pool.threads && pool.made < pool.wanted &&
               pthread_create(&pool.threads[pool.made], NULL, helper_main,
                              NULL) == 0)
            pool.made++;
    }
    pool.work = work;
    pool.arg = arg;
    pool.busy = pool.made;
    pool.round++;
    pthread_cond_broadcast(&pool.start);
    int made = pool.made;
    pthread_mutex_unlock(&pool.own);
    return made;
}

static void host_rest(void *ud)
{
    (void)ud;
    pthread_mutex_lock(&pool.own);
    while (pool.busy)
        pthread_cond_wait(&pool.done, &pool.own);
    pthread_mutex_unlock(&pool.own);
}

static void pool_end(void)
{
    pthread_mutex_lock(&pool.own);
    pool.quit = 1;
    pthread_cond_broadcast(&pool.start);
    pthread_mutex_unlock(&pool.own);
    for (int i = 0; i < pool.made; i++)
        pthread_join(pool.threads[i], NULL);
    free(pool.threads);
    pool.threads = NULL;
    pool.made = 0;
    pool.round = 0;
    pool.quit = 0;
}

/* This program is a prompt: it was given nothing to run, and the
 * environment's own prompt has the terminal (lib/prompt.skep). What is kept in
 * the vat that is spoken to, the prompt says. */
static int prompting;
static int running; /* or a text is run by the environment's runner */
/* That runner is running a statement in a vat that halts: if the turn is
 * kept, it says so itself. */
static int statement_turn;

static void report(SkepVat *vat)
{
    fflush(stdout);
    fprintf(stderr, "error: %s\n%s", skep_error(vat), skep_trace(vat));
}

/* An error with no one left to take it: see SkepHost in skep.h. */
static void host_unhandled(void *ud, int vat, const char *message,
                           const char *trace, int is_result)
{
    (void)ud;
    (void)is_result;
    pthread_mutex_lock(&pool.say);
    fflush(stdout);
    fprintf(stderr, "unhandled error in vat %d: %s\n%s", vat, message, trace);
    pthread_mutex_unlock(&pool.say);
}

/* What the vats share is made read-only, so that a mistake in the VM stops
 * here and does not reach another vat. */
static void host_seal(void *ud, void *mem, size_t len, int on)
{
    (void)ud;
    mprotect(mem, len, on ? PROT_READ : PROT_READ | PROT_WRITE);
}

/* A vat kept a turn that an error stopped: see SkepHost in skep.h. */
static void host_halted(void *ud, int vat, const char *message,
                        const char *trace, int host_turn, int stepped)
{
    (void)ud;
    if ((prompting || statement_turn) && vat == 0)
        return;
    /* Of a statement of the host's own, the error is about to be
     * reported (run_to_end). */
    if (host_turn)
        return;
    pthread_mutex_lock(&pool.say);
    fflush(stdout);
    if (stepped)
        fprintf(stderr, "vat %d stopped at a step\n%s", vat, trace);
    else
        fprintf(stderr, "vat %d halted: %s\n%s", vat, message, trace);
    pthread_mutex_unlock(&pool.say);
}

/* ---------------------------------------------------------- the model port */

/*
 * The host offers one port, `model`, and only when it is started with
 * --driver or --replay. A request to it is answered by a driver process, or
 * by the next entry of a recording made earlier with --record.
 *
 * Requests and replies travel as frames of text lines:
 *
 *     ask                 reply               error
 *     <lines>             <lines>             <lines>
 *     .                   .                   .
 *
 * A body line that starts with a dot is sent with one more dot in front.
 * The last newline of a body is not part of it. The host writes `ask`
 * frames to the driver's standard input and reads `reply` or `error` frames
 * from its standard output. A recording is a file of the frames read.
 *
 * A model takes seconds to answer, and other vats have other things to do,
 * or have asked a model too. So a vat that asks is left waiting and the
 * rest go on, as with a socket. A driver answers one request at a time;
 * when all that are running are at work and another vat asks, one more is
 * started from the same command, up to --drivers of them. With --record
 * there is one driver and it is waited for: a recording has the replies
 * in the order they were asked for, which is how --replay gives them.
 */
enum { DRIVERS_MOST = 64 };
typedef struct {
    FILE *to, *from; /* NULL while it is not running */
    pid_t pid;
    int busy;
} Driver;

/* A request some vat waits on: who asked, which driver has it (or -1),
 * and when it was asked, in the order of asking. */
typedef struct {
    int vat, driver, seen;
    unsigned long turn;
} Asked;

static struct {
    int port;      /* the model port's number, or 0 if there is none */
    const char *command;
    Driver driver[DRIVERS_MOST];
    int drivers;   /* how many there may be */
    Asked *asked;
    int count, room;
    unsigned long turn;
    int out;       /* vats left waiting for a model, in this pass */
    int none;      /* no driver runs, and none could be started */
    FILE *replay, *record;
    int show;      /* print each request before it is answered */
} model;

static void write_frame(FILE *f, const char *kind, const char *body, size_t len)
{
    fprintf(f, "%s\n", kind);
    for (size_t i = 0; i < len;) {
        size_t j = i;
        while (j < len && body[j] != '\n')
            j++;
        if (body[i] == '.')
            fputc('.', f);
        fwrite(body + i, 1, j - i, f);
        fputc('\n', f);
        i = j + 1;
    }
    if (len && body[len - 1] == '\n')
        fputc('\n', f); /* a last line of nothing: what is read is this */
    fputs(".\n", f);
    fflush(f);
}

/* Read one frame. Returns its body, or NULL at the end of the input or if
 * the frame is malformed. Blank lines between frames are skipped. */
static char *read_frame(FILE *f, int *is_error, size_t *len)
{
    char *line = NULL, *body = NULL;
    size_t cap = 0, n = 0, bcap = 0;
    ssize_t got;
    int header = 0, done = 0, lines = 0;
    while (!done && (got = getline(&line, &cap, f)) >= 0) {
        if (got > 0 && line[got - 1] == '\n')
            line[--got] = 0;
        if (!header) {
            if (got > 0 && line[got - 1] == '\r')
                line[--got] = 0;
            if (got == 0)
                continue;
            if (strcmp(line, "reply") != 0 && strcmp(line, "error") != 0)
                break;
            *is_error = line[0] == 'e';
            header = 1;
            continue;
        }
        if (strcmp(line, ".") == 0 || strcmp(line, ".\r") == 0) {
            done = 1;
            break;
        }
        const char *text = line[0] == '.' ? line + 1 : line;
        size_t l = (size_t)(got - (text - line));
        if (n + l + 2 > bcap) {
            bcap = (n + l + 2) * 2;
            body = realloc(body, bcap);
            if (!body)
                break;
        }
        if (lines++)
            body[n++] = '\n';
        memcpy(body + n, text, l);
        n += l;
    }
    free(line);
    if (!done) {
        free(body);
        return NULL;
    }
    if (!body)
        body = malloc(1);
    if (body)
        body[n] = 0;
    *len = n;
    return body;
}

static int start_driver(Driver *d)
{
    int in[2], out[2];
    if (pipe(in) != 0)
        return -1;
    if (pipe(out) != 0) {
        close(in[0]);
        close(in[1]);
        return -1;
    }
    /* A driver started later must not hold the ends of an earlier one's
     * pipes, or that one would never see its input end. */
    fcntl(in[1], F_SETFD, FD_CLOEXEC);
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    fflush(stdout);
    d->pid = fork();
    if (d->pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        close(in[0]);
        close(in[1]);
        close(out[0]);
        close(out[1]);
        execl("/bin/sh", "sh", "-c", model.command, (char *)NULL);
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    if (d->pid < 0) {
        close(in[1]);
        close(out[0]);
        d->pid = 0;
        return -1;
    }
    d->to = fdopen(in[1], "w");
    d->from = fdopen(out[0], "r");
    d->busy = 0;
    signal(SIGPIPE, SIG_IGN); /* a dead driver is reported as an error */
    return d->to && d->from ? 0 : -1;
}

static void stop_driver(Driver *d)
{
    if (d->to)
        fclose(d->to);
    if (d->from)
        fclose(d->from);
    if (d->pid > 0)
        waitpid(d->pid, NULL, 0);
    memset(d, 0, sizeof *d);
}

static void stop_drivers(void)
{
    /* All are told before any is waited for. One still at work is at it
     * for a vat that has ended, and is not waited for. */
    for (int i = 0; i < DRIVERS_MOST; i++)
        if (model.driver[i].to) {
            if (model.driver[i].busy)
                kill(model.driver[i].pid, SIGTERM);
            fclose(model.driver[i].to);
            model.driver[i].to = NULL;
        }
    for (int i = 0; i < DRIVERS_MOST; i++)
        stop_driver(&model.driver[i]);
    if (model.replay)
        fclose(model.replay);
    if (model.record)
        fclose(model.record);
    free(model.asked);
}

/* What the build put into the program for it to start from (see the
 * Makefile): the boot image, or, in the first stage, a compiled kernel. */
extern const char skep_boot[], skep_seed[];
extern const size_t skep_boot_len, skep_seed_len;

/* ---------------------------------------------------------- the clock port */

/*
 * The host also offers the port `clock`. Whatever it is asked, it answers
 * the time now as two whole numbers: the microseconds since 1 January 1970
 * UTC, and the minutes east of UTC that this machine's local time is. What
 * a date is, and how one is printed, is Skep code (lib/time.skep).
 *
 * With --replay the clock is answered from the recording like any other
 * port, and --record writes its answers down, so a recorded run can be
 * played back with the times it saw.
 */
static int clock_port; /* its number, or 0 before it is added */

static char *clock_now(size_t *len)
{
    struct timespec ts;
    struct tm here, utc;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t t = ts.tv_sec;
    localtime_r(&t, &here);
    gmtime_r(&t, &utc);
    /* The two differ by less than a day and a half, so by at most one day
     * of the calendar. */
    int days = here.tm_year != utc.tm_year
                   ? (here.tm_year > utc.tm_year ? 1 : -1)
                   : here.tm_yday - utc.tm_yday;
    long east = days * 1440L + (here.tm_hour - utc.tm_hour) * 60L +
                (here.tm_min - utc.tm_min);
    char *body = malloc(64);
    if (!body)
        return NULL;
    int n = snprintf(body, 64, "%lld %ld",
                     (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000, east);
    *len = n > 0 ? (size_t)n : 0;
    return body;
}

/* -------------------------------------------------------- the process port */

/*
 * The host offers the port `processPort`, and the top level an object
 * `processes` that asks it (lib/os.skep). Asked "run COMMAND", it has the
 * machine's shell run the command, waits for it, and answers a line with
 * how it ended (its exit status, or 128 and the signal's number) and the
 * microseconds it took, then everything it wrote to its output. What it
 * writes to its error output goes where this program's does. So a tool
 * can be a Skep program: this is what runs the others.
 *
 * Asked "feed N" and, on the next line, a command of N bytes followed by
 * any bytes at all, it does the same with those bytes as the command's
 * input. They are put in a file that is the command's standard input and
 * is gone when the command has ended.
 *
 * Asked "start COMMAND", it has the shell run it and does not wait: it
 * answers a number, and what the command reads and writes is from then on
 * a connection with that number, as to another program at a socket. This
 * port is asked for it in the words of the socket port (below): "read",
 * "write", "end" (no more input: it finds the end of it) and "close",
 * and "stop", which has the command told to end.
 */
static int process_port; /* its number, or 0 before it is added */

static int write_all(int fd, const char *p, size_t n);

static char *process_run(const char *text, size_t len, size_t *blen,
                         const char **problem)
{
    const char *line = text, *input = NULL;
    size_t line_len = 0, input_len = 0;
    if (len > 4 && memcmp(text, "run ", 4) == 0) {
        line = text + 4;
        line_len = len - 4;
    } else if (len > 5 && memcmp(text, "feed ", 5) == 0) {
        const char *nl = memchr(text, '\n', len);
        char *end;
        unsigned long count = strtoul(text + 5, &end, 10);
        if (!nl || end != nl || count == 0 ||
            count > len - (size_t)(nl + 1 - text)) {
            *problem = "the process port is asked 'feed N', a line's end, "
                       "a command of N bytes and its input";
            return NULL;
        }
        line = nl + 1;
        line_len = count;
        input = line + count;
        input_len = len - (size_t)(input - text);
    } else {
        *problem = "the process port is asked 'run COMMAND'";
        return NULL;
    }
    /* "( COMMAND\n) < FILE": the line's end lets a command end in a
     * comment. */
    char given[] = "/tmp/skep-input.XXXXXX";
    int fd = input ? mkstemp(given) : -1;
    if (input && (fd < 0 || !write_all(fd, input, input_len))) {
        if (fd >= 0) {
            close(fd);
            unlink(given);
        }
        *problem = "the command's input could not be written";
        return NULL;
    }
    if (fd >= 0)
        close(fd);
    char *command = malloc(line_len + sizeof given + 16);
    size_t cap = 4096, n = 64;
    char *body = malloc(cap);
    if (!command || !body) {
        free(command);
        free(body);
        if (input)
            unlink(given);
        *problem = "out of memory";
        return NULL;
    }
    if (input) {
        command[0] = '(';
        memcpy(command + 1, line, line_len);
        sprintf(command + 1 + line_len, "\n) < %s", given);
    } else {
        memcpy(command, line, line_len);
        command[line_len] = 0;
    }
    fflush(stdout);
    fflush(stderr);
    struct timespec from, to;
    clock_gettime(CLOCK_MONOTONIC, &from);
    FILE *p = popen(command, "r");
    free(command);
    if (!p) {
        free(body);
        if (input)
            unlink(given);
        *problem = "the command could not be started";
        return NULL;
    }
    /* The first 64 bytes are kept for the line that goes before. */
    for (;;) {
        if (n == cap) {
            char *bigger = realloc(body, cap *= 2);
            if (!bigger) {
                pclose(p);
                free(body);
                if (input)
                    unlink(given);
                *problem = "out of memory";
                return NULL;
            }
            body = bigger;
        }
        size_t got = fread(body + n, 1, cap - n, p);
        if (got == 0)
            break;
        n += got;
    }
    int ended = pclose(p);
    clock_gettime(CLOCK_MONOTONIC, &to);
    if (input)
        unlink(given);
    int status = WIFEXITED(ended)     ? WEXITSTATUS(ended)
                 : WIFSIGNALED(ended) ? 128 + WTERMSIG(ended)
                                      : 255;
    long long micros = (long long)(to.tv_sec - from.tv_sec) * 1000000 +
                       (to.tv_nsec - from.tv_nsec) / 1000;
    char head[64];
    int h = snprintf(head, sizeof head, "%d %lld\n", status, micros);
    memcpy(body + 64 - h, head, (size_t)h);
    *blen = (size_t)h + n - 64;
    memmove(body, body + 64 - h, *blen);
    return body;
}

/* -------------------------------------------------------- the console port */

/*
 * The host offers the port `consolePort`, and the top level an object
 * `console` that asks it (lib/os.skep). Asked "line", it answers the next
 * line of this program's standard input after a 1, without the line's
 * end, or a 0 when there are no more. What the program has printed is
 * sent on first, so that whoever is at the other end has seen it: a
 * program that is spoken to through a pipe needs nothing else.
 *
 * Asked "arguments", it answers what the command line had after the
 * file that is run, each followed by a zero byte: `skep tool.skep a b`
 * runs tool.skep, and a and b are for it. Asked "program", it answers
 * that file as the command line had it, or nothing if no file is run:
 * a tool finds what lies beside it by that. They are answers and not
 * something put into the environment, so a journal has them like any answer.
 *
 * The terminal, for a program that edits a line itself (lib/edit.skep;
 * the prompt is such a program, and nothing of a line editor is here):
 *
 *     terminal    what TERM says the terminal is, when standard input
 *                 and output are both one; nothing otherwise
 *     width       how many columns it has, or 80
 *     raw         keys are handed over as they are pressed, unechoed,
 *                 and a paste is marked by the terminal; (nothing)
 *     cooked      the terminal as it was; (nothing)
 *     keys        what has been typed, after a 1: at least one byte, as
 *                 many as are there; a 0 when there is no more input
 *     keys raw    the same, with the terminal as `raw` leaves it
 *     keys line   what "line" answers: the next line, when it has ended
 *     error N<line end>BYTES   written to standard error; (nothing)
 *     prompt      (nothing), when this program is a prompt: it was given
 *                 nothing to run. In any other it is not answered. A
 *                 prompt asks before it shows or reads anything, so that
 *                 one that was saved with an environment stays as it is in a
 *                 program that runs a file from that environment, and goes on
 *                 in one that prompts
 *
 * These are what a person types and sees, now. Under --replay they are
 * answered here all the same and not from the recording, they are not
 * put in one, and --show-requests does not show them. ("line" is a
 * program's input, and is recorded and replayed like any answer.)
 *
 * Nobody is kept waiting by a vat that waits for input. If there is
 * none yet, the vat that asked is left waiting, as for a socket, and the
 * others run; standard input is among what `parked` waits for.
 */
static int console_port; /* its number, or 0 before it is added */
static const char *script_file; /* the file that is run, if one is */
static char **script_args; /* what followed it on the command line */
static int script_argc;

/* Standard input is read here and nowhere else, so that a line and a
 * key come out of the same bytes in the order they went in. */
static struct {
    char buf[65536];
    size_t n, pos;
    int eof;
    char *line; /* a line that has begun and not ended yet */
    size_t line_n, line_cap;
} input;

/* What the vats that were left waiting wait for (the sockets, below). */
enum { PARKED_MOST = 257 };
static struct pollfd parked[PARKED_MOST];
static int parked_count;
static int parked_kept; /* of these, the ones a program goes on for */
static int parked_owed; /* and the ones a statement is not over before */

/* `wants` is what is said of a socket with "wait": 0 to 2, or -1. */
static void park_fd(int fd, short events, int wants)
{
    if (parked_count < PARKED_MOST) {
        parked[parked_count].fd = fd;
        parked[parked_count++].events = events;
    }
    parked_kept += wants != 0;
    parked_owed += wants == 2;
}

/* Can something be handed over without waiting for it? */
static int input_ready(void)
{
    if (input.pos < input.n || input.eof)
        return 1;
    struct pollfd p = {STDIN_FILENO, POLLIN, 0};
    return poll(&p, 1, 0) > 0;
}

/* Read what there is; waits if there is nothing yet. */
static void input_fill(void)
{
    ssize_t got;
    do
        got = read(STDIN_FILENO, input.buf, sizeof input.buf);
    while (got < 0 && errno == EINTR);
    input.pos = 0;
    input.n = got > 0 ? (size_t)got : 0;
    if (got <= 0)
        input.eof = 1;
}

/* The vat that asked waits for standard input. */
static void input_park(int *later)
{
    *later = 1;
    for (int i = 0; i < parked_count; i++)
        if (parked[i].fd == STDIN_FILENO)
            return;
    park_fd(STDIN_FILENO, POLLIN, -1);
}

/* The terminal handed over key by key, and as it was. Switching must
 * not throw away what has been typed ahead, and must not wait for
 * anything: waiting for output to drain would hold the terminal in line
 * mode until whoever is on the other side has read it, and on a
 * pseudo-terminal on BSD and macOS that can be long enough for the next
 * keys to arrive first and be edited by the terminal driver. */
static struct {
    struct termios saved;
    int raw, registered;
} term;

static void term_write(const char *s, size_t n)
{
    while (n > 0) {
        ssize_t w = write(STDOUT_FILENO, s, n);
        if (w <= 0)
            return;
        s += w;
        n -= (size_t)w;
    }
}

static void term_cooked(void)
{
    if (term.raw) {
        fflush(stdout);
        term_write("\x1b[?2004l", 8);
        tcsetattr(STDIN_FILENO, TCSANOW, &term.saved);
        term.raw = 0;
    }
}

static int term_raw(void)
{
    struct termios t;
    if (term.raw)
        return 1;
    if (tcgetattr(STDIN_FILENO, &term.saved) != 0)
        return 0;
    if (!term.registered) {
        atexit(term_cooked);
        term.registered = 1;
    }
    t = term.saved;
    t.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    t.c_cflag |= CS8;
    t.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &t) != 0)
        return 0;
    term.raw = 1;
    fflush(stdout);
    term_write("\x1b[?2004h", 8);
    return 1;
}

static char *console_copy(const char *s, size_t n, size_t *blen,
                          const char **problem)
{
    char *out = malloc(n + 1);
    if (!out) {
        *problem = "out of memory";
        return NULL;
    }
    if (n)
        memcpy(out, s, n);
    *blen = n;
    return out;
}

static char *console_line(const char *text, size_t len, size_t *blen,
                          const char **problem, int *later)
{
    if (len == 8 && memcmp(text, "terminal", 8) == 0) {
        const char *name = getenv("TERM");
        if (!name || !isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
            name = "";
        return console_copy(name, strlen(name), blen, problem);
    }
    if (len == 6 && memcmp(text, "prompt", 6) == 0) {
        /* A prompt that came with the environment, into a program that was
         * given something to run, waits here: it is not asked to end,
         * and it shows nothing. Nobody waits for it either. */
        if (!prompting) {
            *later = 1;
            return NULL;
        }
        return console_copy("", 0, blen, problem);
    }
    if (len == 5 && memcmp(text, "width", 5) == 0) {
        char said[16];
        int cols = 80;
#ifdef TIOCGWINSZ
        struct winsize ws;
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
            cols = ws.ws_col;
#endif
        int k = snprintf(said, sizeof said, "%d", cols);
        return console_copy(said, (size_t)k, blen, problem);
    }
    if (len == 3 && memcmp(text, "raw", 3) == 0) {
        if (!term_raw()) {
            *problem = "standard input is not a terminal";
            return NULL;
        }
        return console_copy("", 0, blen, problem);
    }
    if (len == 6 && memcmp(text, "cooked", 6) == 0) {
        term_cooked();
        return console_copy("", 0, blen, problem);
    }
    if (len > 6 && memcmp(text, "error ", 6) == 0) {
        const char *end = memchr(text, '\n', len);
        size_t count = end ? (size_t)strtoul(text + 6, NULL, 10) : len;
        if (!end || count != len - (size_t)(end + 1 - text)) {
            *problem = "the console port is asked 'error N', a line's end "
                       "and N bytes";
            return NULL;
        }
        fflush(stdout);
        fwrite(end + 1, 1, count, stderr);
        fflush(stderr);
        return console_copy("", 0, blen, problem);
    }
    int raw_keys = len == 8 && memcmp(text, "keys raw", 8) == 0;
    if (raw_keys || (len == 4 && memcmp(text, "keys", 4) == 0)) {
        fflush(stdout);
        /* An editor says with each key it waits for how it wants the
         * terminal, so that one that goes on in a program started from
         * a saved image or a journal has it so there too. */
        if (raw_keys && !term.raw && !term_raw()) {
            *problem = "standard input is not a terminal";
            return NULL;
        }
        if (input.pos == input.n && !input.eof) {
            if (!input_ready()) {
                input_park(later);
                return NULL;
            }
            input_fill();
        }
        size_t n = input.n - input.pos;
        char *out = malloc(n + 1);
        if (!out) {
            *problem = "out of memory";
            return NULL;
        }
        out[0] = n ? '1' : '0';
        memcpy(out + 1, input.buf + input.pos, n);
        input.pos = input.n;
        *blen = n + 1;
        return out;
    }
    if (len == 9 && memcmp(text, "arguments", 9) == 0) {
        size_t all = 1;
        for (int i = 0; i < script_argc; i++)
            all += strlen(script_args[i]) + 1;
        char *out = malloc(all);
        if (!out) {
            *problem = "out of memory";
            return NULL;
        }
        size_t n = 0;
        for (int i = 0; i < script_argc; i++) {
            size_t k = strlen(script_args[i]) + 1;
            memcpy(out + n, script_args[i], k);
            n += k;
        }
        *blen = n;
        return out;
    }
    if (len == 7 && memcmp(text, "program", 7) == 0) {
        size_t n = script_file ? strlen(script_file) : 0;
        char *out = malloc(n + 1);
        if (!out) {
            *problem = "out of memory";
            return NULL;
        }
        if (n)
            memcpy(out, script_file, n);
        *blen = n;
        return out;
    }
    if (!(len == 4 && memcmp(text, "line", 4) == 0) &&
        !(len == 9 && memcmp(text, "keys line", 9) == 0)) {
        *problem = "the console port is asked 'line', 'keys', 'keys raw', "
                   "'keys line', 'arguments', 'program', 'terminal', "
                   "'width', 'raw', 'cooked', 'prompt' or 'error N'";
        return NULL;
    }
    fflush(stdout);
    /* The line is gathered here until its end has come, across as many
     * looks at this request as that takes. */
    int ended = 0;
    while (!ended) {
        if (input.pos == input.n) {
            if (input.eof)
                break;
            if (!input_ready()) {
                input_park(later);
                return NULL;
            }
            input_fill();
            continue;
        }
        char c = input.buf[input.pos++];
        if (c == '\n') {
            ended = 1;
            break;
        }
        if (input.line_n + 1 >= input.line_cap) {
            size_t cap = input.line_cap ? input.line_cap * 2 : 256;
            char *bigger = realloc(input.line, cap);
            if (!bigger) {
                *problem = "out of memory";
                return NULL;
            }
            input.line = bigger;
            input.line_cap = cap;
        }
        input.line[input.line_n++] = c;
    }
    size_t n = input.line_n;
    char *body = malloc(n + 1);
    if (!body) {
        *problem = "out of memory";
        return NULL;
    }
    body[0] = !ended && n == 0 ? '0' : '1';
    if (n)
        memcpy(body + 1, input.line, n);
    input.line_n = 0;
    *blen = body[0] == '0' ? 1 : n + 1;
    return body;
}

/* ----------------------------------------------------------- the file port */

/*
 * The host offers the port `filePort`, and the top level an object
 * `files` that asks it (lib/os.skep). A file is read and written whole.
 *
 *     read PATH                       the file's bytes
 *     write N<line end>PATH BYTES     (nothing)   a path of N bytes, then
 *     append N<line end>PATH BYTES    (nothing)   what is to be put there
 *     list PATH                       the names in a directory, a line's
 *                                     end after each, in order
 *     stat PATH                       none | file SIZE MICROS |
 *                                     directory | other
 *     remove PATH                     (nothing)   a file, or a directory
 *                                                 with nothing in it
 *     rename N<line end>FROM TO       (nothing)
 *     mkdir PATH                      (nothing)
 *
 * MICROS is when the file was last changed, in microseconds since 1970.
 * What goes wrong is said in a few fixed ways, the same on every
 * machine, so that a program's output does not depend on which it ran on.
 */
static int file_port; /* its number, or 0 before it is added */

static char *read_file(const char *path, size_t *len);

static const char *file_problem(int e)
{
    switch (e) {
    case ENOENT:
        return "there is no such file";
    case EACCES:
    case EPERM:
    case EROFS:
        return "that is not allowed";
    case EISDIR:
        return "that is a directory";
    case ENOTDIR:
        return "that is not a directory";
    case EEXIST:
        return "something is there already";
    case ENOTEMPTY:
        return "that directory is not empty";
    case ENOMEM:
        return "out of memory";
    default:
        return "the machine could not do that";
    }
}

/* A path as C wants it, or NULL with `problem` set. */
static char *file_path(const char *p, size_t n, const char **problem)
{
    if (n == 0 || memchr(p, 0, n)) {
        *problem = "a path is not empty and has no zero byte in it";
        return NULL;
    }
    char *path = malloc(n + 1);
    if (!path) {
        *problem = "out of memory";
        return NULL;
    }
    memcpy(path, p, n);
    path[n] = 0;
    return path;
}

static int by_bytes(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static char *file_list(const char *path, size_t *blen, const char **problem)
{
    DIR *d = opendir(path);
    if (!d) {
        *problem = file_problem(errno);
        return NULL;
    }
    char **names = NULL;
    size_t count = 0, cap = 0, all = 1;
    struct dirent *e;
    int ok = 1;
    while (ok && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        if (count == cap) {
            char **bigger = realloc(names, (cap = cap ? cap * 2 : 64) * sizeof *names);
            if (!bigger) {
                ok = 0;
                break;
            }
            names = bigger;
        }
        size_t k = strlen(e->d_name);
        names[count] = malloc(k + 1);
        if (!names[count]) {
            ok = 0;
            break;
        }
        memcpy(names[count++], e->d_name, k + 1);
        all += k + 1;
    }
    closedir(d);
    char *out = ok ? malloc(all) : NULL;
    size_t n = 0;
    if (out) {
        if (count) /* a directory with nothing in it has no array */
            qsort(names, count, sizeof *names, by_bytes);
        for (size_t i = 0; i < count; i++) {
            size_t k = strlen(names[i]);
            memcpy(out + n, names[i], k);
            n += k;
            out[n++] = '\n';
        }
    } else {
        *problem = "out of memory";
    }
    for (size_t i = 0; i < count; i++)
        free(names[i]);
    free(names);
    *blen = n;
    return out;
}

/* An answer of no bytes: something to free, and not NULL. */
static char *nothing(size_t *blen, const char **problem)
{
    char *out = malloc(1);
    if (!out)
        *problem = "out of memory";
    *blen = 0;
    return out;
}

static char *file_ask(const char *text, size_t len, size_t *blen,
                      const char **problem)
{
    static const char usage[] =
        "the file port is asked 'read PATH', 'write N', 'append N', "
        "'list PATH', 'stat PATH', 'remove PATH', 'rename N' or 'mkdir PATH'";
    const char *sp = memchr(text, ' ', len);
    size_t word = sp ? (size_t)(sp - text) : 0;
    const char *rest = sp ? sp + 1 : NULL;
    size_t rest_len = sp ? len - word - 1 : 0;
#define IS(w) (word == sizeof(w) - 1 && memcmp(text, w, word) == 0)
    if (IS("write") || IS("append") || IS("rename")) {
        /* A count, a line's end, a path of that many bytes, the rest. */
        const char *nl = memchr(rest, '\n', rest_len);
        char *end = NULL;
        /* The count is read only when its line has an end, so that
         * nothing past the request is looked at. */
        unsigned long count = nl ? strtoul(rest, &end, 10) : 0;
        if (!nl || end != nl || count == 0 ||
            count > rest_len - (size_t)(nl + 1 - rest)) {
            *problem = usage;
            return NULL;
        }
        const char *more = nl + 1 + count;
        size_t more_len = rest_len - (size_t)(more - rest);
        char *path = file_path(nl + 1, count, problem);
        if (!path)
            return NULL;
        if (IS("rename")) {
            char *to = file_path(more, more_len, problem);
            if (to && rename(path, to) != 0)
                *problem = file_problem(errno);
            free(to);
        } else {
            FILE *out = fopen(path, IS("write") ? "wb" : "ab");
            int e = errno;
            if (out && fwrite(more, 1, more_len, out) != more_len)
                e = errno ? errno : EIO;
            else if (out)
                e = 0;
            if (out && fclose(out) != 0 && !e)
                e = errno ? errno : EIO;
            if (e)
                *problem = file_problem(e);
        }
        free(path);
        return *problem ? NULL : nothing(blen, problem);
    }
    if (!(IS("read") || IS("list") || IS("stat") || IS("remove") ||
          IS("mkdir"))) {
        *problem = usage;
        return NULL;
    }
    char *path = file_path(rest, rest_len, problem);
    if (!path)
        return NULL;
    char *out = NULL;
    struct stat st;
    if (IS("read")) {
        if (stat(path, &st) != 0)
            *problem = file_problem(errno);
        else if (S_ISDIR(st.st_mode))
            *problem = file_problem(EISDIR);
        else if (!(out = read_file(path, blen)))
            *problem = file_problem(errno ? errno : EIO);
    } else if (IS("list")) {
        out = file_list(path, blen, problem);
    } else if (IS("stat")) {
        out = malloc(96);
        if (!out) {
            *problem = "out of memory";
        } else if (stat(path, &st) != 0) {
            if (errno == ENOENT || errno == ENOTDIR)
                *blen = (size_t)sprintf(out, "none");
            else
                *problem = file_problem(errno);
        } else if (S_ISDIR(st.st_mode)) {
            *blen = (size_t)sprintf(out, "directory");
        } else if (S_ISREG(st.st_mode)) {
            *blen = (size_t)sprintf(out, "file %lld %lld",
                                    (long long)st.st_size,
                                    (long long)st.st_mtime * 1000000);
        } else {
            *blen = (size_t)sprintf(out, "other");
        }
        if (*problem) {
            free(out);
            out = NULL;
        }
    } else if (IS("remove")) {
        if (remove(path) != 0)
            *problem = file_problem(errno);
        else
            out = nothing(blen, problem);
    } else {
        if (mkdir(path, 0777) != 0)
            *problem = file_problem(errno);
        else
            out = nothing(blen, problem);
    }
#undef IS
    free(path);
    return out;
}

static SkepEnv *env;

/* --------------------------------------------------------- the socket port */

/*
 * The host offers the port `socketPort`, and the top level an object
 * `sockets` that asks it (lib/net.skep). A socket is known to Skep code by
 * a number the host gives it. No number is given twice, in this run or
 * (as good as) in another: an environment that goes on from its journal holds
 * the numbers of sockets that are gone, and a vat may hold the number of
 * one that was closed, and neither is to find itself reading somebody
 * else's connection. The requests:
 *
 *     listen unix PATH            N        a socket of this machine's
 *     listen tcp HOST PORT        N PORT   PORT 0 asks for any that is free
 *     connect unix PATH           N
 *     connect tcp HOST PORT       N
 *     accept N                    M        the next one to connect to N
 *     read N MOST                 1BYTES   as many as are there, at most
 *                                          MOST; 0 when the other end has
 *                                          closed
 *     read N MOST MILLIS                   the same, and 2 when nothing
 *                                          has come for that long
 *     write N<line end>BYTES      COUNT    all of them
 *     wait N 0|1|2                (nothing)  what a read of N that finds
 *                                          nothing means: 0, nothing waits
 *                                          for it; 1, the program goes on
 *                                          for it; 2, a statement is not
 *                                          over before it has come
 *     wait N 2 MILLIS             (nothing)  the same, for so long; then 1
 *     end N                       (nothing)  nothing more will be written
 *     close N                     (nothing)
 *
 * `connect`, `accept` and `read` are those that can find nothing to answer
 * with yet. The vat that asked is then left waiting, as a vat waits for any
 * port, and the others run: what is waited for is noted in `parked`, and
 * the request is looked at again when the socket has something. So a vat
 * that reads from a socket waits by itself, and a server is a vat that
 * accepts and one vat for each connection.
 */
enum { SOCKETS_MOST = 256, READ_MOST = 65536 };

static int socket_port; /* its number, or 0 before it is added */
static struct {
    int fd; /* 0 when the place is free: no socket is standard input */
    int listening;
    long long id; /* what Skep code knows it by */
    pid_t pid;    /* the command at the other end, if this port began it */
    int told;     /* and it has been told to end */
    long long until; /* when a read that waits gives up, or 0 */
    int wants; /* who waits for what comes ("wait"), or -1: nobody said */
    long long owed; /* until when a statement waits for it, or 0 */
    size_t sent;    /* how much of what is being written has gone */
    int writer;     /* the vat that is writing it, while `sent` is not 0 */
    int dialer;     /* while it is being connected: 1 more than the number
                     * of the vat that asked */
    unsigned long dialed; /* and what the vat asked, as a sum */
    short quiet;   /* what has not come, as all were asked at once (look_begin) */
} sockets[SOCKETS_MOST];
static long long socket_last; /* the number given last */


static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* When the first of the reads that wait for no longer than so much gives
 * up, or 0 if none of those that are `parked` does. */
static long long first_deadline(void)
{
    long long first = 0;
    for (int i = 0; i < SOCKETS_MOST; i++) {
        int k = 0;
        if (sockets[i].fd && sockets[i].owed && parked_owed &&
            (!first || sockets[i].owed < first))
            first = sockets[i].owed;
        if (!sockets[i].fd || !sockets[i].until)
            continue;
        while (k < parked_count && parked[k].fd != sockets[i].fd)
            k++;
        if (k == parked_count)
            sockets[i].until = 0; /* who waited for it is gone */
        else if (!first || sockets[i].until < first)
            first = sockets[i].until;
    }
    return first;
}

/* Whether a read that gives up in the end is one that a statement is not
 * over before. It is, unless nothing waits for it ("wait N 0"): a server
 * gives up on a connection that is only kept open as well, and as long as a
 * browser has a page of it there is always one of those. */
static int deadline_counts(void)
{
    for (int i = 0; i < SOCKETS_MOST; i++)
        for (int k = 0; k < parked_count; k++)
            if (sockets[i].fd && sockets[i].until && sockets[i].wants &&
                parked[k].fd == sockets[i].fd)
                return 1;
    return 0;
}

/* Wait until something `parked` has come, or a read gives up. */
static int wait_parked(void)
{
    long long first = first_deadline(), left = -1;
    /* Whoever reads what was printed may be what is waited for. */
    fflush(stdout);
    if (first) {
        left = first - now_ms();
        if (left < 0)
            left = 0;
        if (left > 3600000)
            left = 3600000; /* it is looked at again then */
    }
    return poll(parked, (nfds_t)parked_count, (int)left);
}

/*
 * For a TCP connection: what is written goes at once, and the machine
 * looks from time to time whether the other is still there, so that one
 * that was switched off or cut off is found out in about a minute and
 * not never. On another kind of socket none of it is possible, and none
 * is needed.
 */
static void socket_care(int fd)
{
    int on = 1, idle = 30, every = 10, times = 3;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
#if defined TCP_KEEPIDLE
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
#elif defined TCP_KEEPALIVE
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPALIVE, &idle, sizeof idle);
#endif
#if defined TCP_KEEPINTVL && defined TCP_KEEPCNT
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &every, sizeof every);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &times, sizeof times);
#endif
    (void)idle;
    (void)every;
    (void)times;
}

static long long socket_new(int fd, int listening)
{
    /* A command that is run later is not to hold this end open. */
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    /* Nobody waits in a write (socket_write). It is said of the socket, and
     * not of each write with MSG_DONTWAIT, which POSIX does not have and a
     * Mac does not heed when something is sent. */
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    socket_care(fd);
    if (!socket_last)
        socket_last = (long long)time(NULL) * 1000000 +
                      (long long)(getpid() % 1000) * 1000;
    for (int i = 0; i < SOCKETS_MOST; i++)
        if (!sockets[i].fd) {
            sockets[i].fd = fd;
            sockets[i].listening = listening;
            sockets[i].pid = 0;
            sockets[i].told = 0;
            sockets[i].until = 0;
            sockets[i].wants = -1;
            sockets[i].owed = 0;
            sockets[i].sent = 0;
            sockets[i].dialer = 0;
            sockets[i].quiet = 0;
            sockets[i].id = ++socket_last;
            return sockets[i].id;
        }
    close(fd);
    return 0;
}

/*
 * Let in the next who knocks at a listening socket: the number of the
 * connection, or 0 if there is none after all, and the vat waits on. Nothing
 * that is wrong with one visitor ends the waiting, since a door that nobody
 * waits at is worse than one that is shut: the machine goes on taking
 * connections for it, and who comes waits for ever. So one that left
 * again is nobody, and one there is no room for is sent away. For when that is
 * because this program may open no more files, one is kept open to be given
 * up for a moment: to send somebody away he has to be let in.
 */
static int spare_file = -1;

static void spare_keep(void)
{
    if (spare_file < 0 && (spare_file = open("/dev/null", O_RDONLY)) >= 0)
        fcntl(spare_file, F_SETFD, FD_CLOEXEC);
}

static long long socket_accept(int door, const char **problem)
{
    int fd;
    do
        fd = accept(door, NULL, NULL);
    while (fd < 0 && errno == EINTR);
    if (fd >= 0) {
        spare_keep();
        return socket_new(fd, 0); /* 0, and closed, if there is no place */
    }
    if (errno == EMFILE || errno == ENFILE) {
        if (spare_file >= 0) {
            close(spare_file);
            spare_file = -1;
        }
        fd = accept(door, NULL, NULL);
        if (fd >= 0)
            close(fd);
        spare_keep();
    } else if (errno == EBADF || errno == EINVAL || errno == ENOTSOCK) {
        *problem = "nobody can be accepted there any more";
    }
    return 0;
}

/* The socket a request names after its first word, or -1 with the
 * problem set. `rest` is left after the number. */
static int socket_named(const char *text, size_t len, size_t word,
                        const char **rest, const char **problem)
{
    char number[24];
    size_t n = 0;
    while (word + n < len && n + 1 < sizeof number &&
           text[word + n] >= '0' && text[word + n] <= '9') {
        number[n] = text[word + n];
        n++;
    }
    number[n] = 0;
    long long id = n ? atoll(number) : 0;
    for (int i = 0; id && i < SOCKETS_MOST; i++)
        if (sockets[i].fd && sockets[i].id == id) {
            *rest = text + word + n;
            return i;
        }
    *problem = "that socket is not open";
    return -1;
}

static int socket_address(const char *spec, struct sockaddr_storage *a,
                          socklen_t *alen, const char **problem)
{
    memset(a, 0, sizeof *a);
    if (!strncmp(spec, "unix ", 5)) {
        struct sockaddr_un *u = (struct sockaddr_un *)a;
        if (strlen(spec + 5) >= sizeof u->sun_path) {
            *problem = "that is too long a name for a socket";
            return 0;
        }
        u->sun_family = AF_UNIX;
        strcpy(u->sun_path, spec + 5);
        *alen = sizeof *u;
        return 1;
    }
    if (!strncmp(spec, "tcp ", 4)) {
        struct sockaddr_in *in = (struct sockaddr_in *)a;
        char host[64];
        int port = -1;
        if (sscanf(spec + 4, "%63s %d", host, &port) != 2 || port < 0 ||
            port > 65535) {
            *problem = "a TCP socket is named by a host and a port";
            return 0;
        }
        in->sin_family = AF_INET;
        in->sin_port = htons((uint16_t)port);
        if (inet_pton(AF_INET, host, &in->sin_addr) != 1) {
            /* A name, not numbers: ask the machine. */
            struct addrinfo hints, *found = NULL;
            memset(&hints, 0, sizeof hints);
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(host, NULL, &hints, &found) != 0 || !found) {
                *problem = "that host is not known";
                return 0;
            }
            in->sin_addr = ((struct sockaddr_in *)found->ai_addr)->sin_addr;
            freeaddrinfo(found);
        }
        *alen = sizeof *in;
        return 1;
    }
    *problem = "a socket is 'unix PATH' or 'tcp HOST PORT'";
    return 0;
}

static int socket_ready(int s)
{
    struct pollfd p = {sockets[s].fd, POLLIN, 0};
    return !(sockets[s].quiet & POLLIN) && poll(&p, 1, 0) > 0;
}

/* Commands whose connection was closed and that had not ended yet: they
 * are looked at now and then, so that none is left as a dead entry in the
 * machine's table. */
static struct {
    pid_t pid;
    int told; /* to end */
} departing[SOCKETS_MOST];

/*
 * Has a command ended? If so it is taken out of the machine's table. A
 * signal to its group reaches those that are in it at that moment, and a
 * shell that is just starting a program holds signals back while it does:
 * it starts the program, and only then ends, and the program was not
 * there to be told. A shell that has ended starts nothing more, so what
 * it leaves is told once again, and that before the entry goes: until
 * then the number is nobody else's.
 */
static int program_over(pid_t pid, int told)
{
    siginfo_t how;
    memset(&how, 0, sizeof how);
    if (waitid(P_PID, (id_t)pid, &how, WEXITED | WNOHANG | WNOWAIT) == 0 &&
        how.si_pid == 0)
        return 0;
    if (told)
        kill(-pid, SIGTERM);
    waitpid(pid, NULL, WNOHANG);
    return 1;
}

/* Tell a command to end, and what it started. Most end at once, and are
 * waited for; one that takes its time is looked at again when its
 * connection is closed. 1 if it has ended. */
static int program_end(pid_t pid)
{
    kill(-pid, SIGTERM);
    for (int k = 0; k < 50; k++) {
        if (program_over(pid, 1))
            return 1;
        poll(NULL, 0, 1);
    }
    return 0;
}

static void programs_reap(void)
{
    for (int i = 0; i < SOCKETS_MOST; i++)
        if (departing[i].pid && program_over(departing[i].pid,
                                             departing[i].told))
            departing[i].pid = 0;
}

static void socket_close(int s)
{
    close(sockets[s].fd);
    sockets[s].fd = 0;
    programs_reap();
    if (sockets[s].pid && !program_over(sockets[s].pid, sockets[s].told))
        for (int i = 0; i < SOCKETS_MOST; i++)
            if (!departing[i].pid) {
                departing[i].pid = sockets[s].pid;
                departing[i].told = sockets[s].told;
                break;
            }
}

/* At the end: every command finds the end of its input. One that does not
 * end by itself then is told to. */
static void stop_programs(void)
{
    int left = 1;
    for (int i = 0; i < SOCKETS_MOST; i++)
        if (sockets[i].fd && sockets[i].pid)
            socket_close(i);
    for (int k = 0; k < 50 && left; k++) {
        programs_reap();
        left = 0;
        for (int i = 0; i < SOCKETS_MOST; i++)
            left |= departing[i].pid != 0;
        if (left)
            poll(NULL, 0, 10);
    }
    for (int i = 0; i < SOCKETS_MOST; i++)
        if (departing[i].pid)
            program_end(departing[i].pid);
}

/* "start COMMAND", asked of the process port. */
static char *program_start(const char *text, size_t len, size_t *blen,
                           const char **problem)
{
    int ends[2];
    char *command = malloc(len + 1), *body = malloc(32);
    if (!command || !body || socketpair(AF_UNIX, SOCK_STREAM, 0, ends) != 0) {
        *problem = command && body ? "the command could not be started"
                                   : "out of memory";
        free(command);
        free(body);
        return NULL;
    }
    memcpy(command, text, len);
    command[len] = 0;
    fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    /* A group of its own, so that telling it to end tells what the shell
     * started for it too. Both sides say so: either may be first. */
    if (pid >= 0)
        setpgid(pid, pid);
    if (pid == 0) {
        signal(SIGPIPE, SIG_DFL);
        dup2(ends[1], 0);
        dup2(ends[1], 1);
        if (ends[1] > 1)
            close(ends[1]);
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    free(command);
    close(ends[1]);
    signal(SIGPIPE, SIG_IGN); /* one that has gone is an answer, not a blow */
    long long id = pid > 0 ? socket_new(ends[0], 0) : 0;
    if (!id) {
        if (pid > 0)
            program_end(pid);
        else
            close(ends[0]);
        free(body);
        *problem = pid > 0 ? "too many sockets are open"
                           : "the command could not be started";
        return NULL;
    }
    for (int i = 0; i < SOCKETS_MOST; i++)
        if (sockets[i].fd && sockets[i].id == id)
            sockets[i].pid = pid;
    *blen = (size_t)sprintf(body, "%lld", id);
    return body;
}

/* The vat whose request is being looked at. */
static SkepVat *asking_vat;

static int still_waits(int id)
{
    SkepVat *v = NULL;
    while ((v = skep_env_waiting_after(env, v)) != NULL)
        if (skep_vat_id(v) == id)
            return 1;
    return 0;
}

/*
 * Write what a vat asked to have written, as much as goes without waiting
 * for the other end to read: 1 if that is the end of it, 0 if there is
 * more and the vat is left waiting, or with `problem` set. It asks again
 * each time the waiting vats are looked at, and is taken up where it was.
 * What two vats write to one socket is not mixed: the second waits.
 */
static int socket_write(int s, const char *p, size_t n, const char **problem)
{
    int id = skep_vat_id(asking_vat);
    if (sockets[s].sent && sockets[s].writer != id) {
        if (!still_waits(sockets[s].writer)) {
            *problem = "what another vat was writing was cut off";
            return 0;
        }
    } else {
        size_t done = sockets[s].sent;
        while (done < n) {
            ssize_t w = write(sockets[s].fd, p + done, n - done);
            if (w < 0 && errno == EINTR)
                continue;
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            if (w <= 0) {
                sockets[s].sent = 0;
                *problem = "the other end is gone";
                return 0;
            }
            done += (size_t)w;
        }
        sockets[s].sent = done < n ? done : 0;
        sockets[s].writer = id;
        if (done == n)
            return 1;
    }
    park_fd(sockets[s].fd, POLLOUT, -1);
    return 0;
}

/*
 * Connect to `where`, without anybody but the vat that asked waiting for
 * it: a machine that is not there may take minutes to be found out. It
 * asks again each time the waiting vats are looked at, and by then there
 * is a socket that is being connected for it. Returns the socket's number,
 * or 0 with `problem` set, or 0 with `later` set.
 */
static long long socket_dial(const char *where, const char **problem,
                             int *later)
{
    int dialer = skep_vat_id(asking_vat) + 1, at = -1, wrong = 0;
    socklen_t size = sizeof wrong;
    unsigned long sum = 5381;
    for (const char *p = where; *p; p++)
        sum = sum * 33 + (unsigned char)*p;
    for (int i = 0; i < SOCKETS_MOST; i++) {
        if (!sockets[i].fd || !sockets[i].dialer)
            continue;
        if (sockets[i].dialer == dialer && sockets[i].dialed == sum)
            at = i;
        else if (sockets[i].dialer == dialer ||
                 !still_waits(sockets[i].dialer - 1))
            socket_close(i); /* who asked was stopped, or is gone */
    }
    if (at < 0) {
        struct sockaddr_storage a;
        socklen_t alen = 0;
        if (!socket_address(where, &a, &alen, problem))
            return 0;
        int fd = socket(a.ss_family, SOCK_STREAM, 0), going = 1;
        /* A path is answered at once, or its door has a long row before it:
         * there is nothing that could be looked at to see when it is
         * over. */
        if (fd >= 0 && a.ss_family == AF_UNIX) {
            going = 0;
            if (connect(fd, (struct sockaddr *)&a, alen) != 0) {
                close(fd);
                fd = -1;
            }
        }
        if (fd < 0) {
            *problem = "cannot connect there";
            return 0;
        }
        long long id = socket_new(fd, 0);
        if (!id) {
            *problem = "too many sockets are open";
            return 0;
        }
        if (!going)
            return id;
        for (at = 0; sockets[at].fd != fd || sockets[at].id != id; at++)
            ;
        if (connect(fd, (struct sockaddr *)&a, alen) != 0 &&
            errno != EINPROGRESS && errno != EINTR) {
            socket_close(at);
            *problem = "cannot connect there";
            return 0;
        }
        sockets[at].dialer = dialer;
        sockets[at].dialed = sum;
    }
    struct pollfd p = {sockets[at].fd, POLLOUT, 0};
    if ((sockets[at].quiet & POLLOUT) || poll(&p, 1, 0) <= 0) {
        park_fd(sockets[at].fd, POLLOUT, 2);
        *later = 1;
        return 0;
    }
    sockets[at].dialer = 0;
    if (getsockopt(sockets[at].fd, SOL_SOCKET, SO_ERROR, &wrong, &size) != 0 ||
        wrong) {
        socket_close(at);
        *problem = "cannot connect there";
        return 0;
    }
    return sockets[at].id;
}

/*
 * Answer a request to the socket port. Returns the answer, or NULL with
 * `problem` set, or NULL with `later` set when there is nothing to answer
 * with yet: then the socket is in `parked`.
 */
static char *socket_ask(const char *text, size_t len, size_t *blen,
                        const char **problem, int *later)
{
    char *body = malloc(64);
    char *spec = malloc(len + 1);
    const char *rest = NULL;
    if (!body || !spec) {
        free(body);
        free(spec);
        *problem = "out of memory";
        return NULL;
    }
    memcpy(spec, text, len);
    spec[len] = 0;
    *blen = 0;
    if (!strncmp(spec, "connect ", 8)) {
        long long id = socket_dial(spec + 8, problem, later);
        if (id)
            *blen = (size_t)sprintf(body, "%lld", id);
    } else if (!strncmp(spec, "listen ", 7)) {
        const char *where = spec + 7;
        struct sockaddr_storage a;
        socklen_t alen = 0;
        int fd = -1;
        long long id = 0;
        if (socket_address(where, &a, &alen, problem)) {
            fd = socket(a.ss_family, SOCK_STREAM, 0);
            if (fd >= 0 && a.ss_family == AF_INET) {
                int on = 1;
                setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
            }
            if (fd >= 0 && a.ss_family == AF_UNIX)
                unlink(where + 5); /* what an earlier listener left */
            mode_t mask = umask(077); /* a path is its owner's alone */
            int ok = fd >= 0 && bind(fd, (struct sockaddr *)&a, alen) == 0 &&
                     listen(fd, SOMAXCONN) == 0;
            umask(mask);
            spare_keep();
            if (!ok) {
                *problem = "cannot listen there";
                if (fd >= 0)
                    close(fd);
            } else if (!(id = socket_new(fd, 1))) {
                *problem = "too many sockets are open";
            } else if (a.ss_family == AF_INET) {
                alen = sizeof a;
                getsockname(fd, (struct sockaddr *)&a, &alen);
                *blen = (size_t)sprintf(
                    body, "%lld %d", id,
                    ntohs(((struct sockaddr_in *)&a)->sin_port));
            } else {
                *blen = (size_t)sprintf(body, "%lld", id);
            }
        }
    } else if (!strncmp(spec, "accept ", 7)) {
        int s = socket_named(spec, len, 7, &rest, problem);
        if (s >= 0 && !sockets[s].listening) {
            *problem = "that socket does not listen";
        } else if (s >= 0 && !socket_ready(s)) {
            park_fd(sockets[s].fd, POLLIN, sockets[s].wants);
            *later = 1;
        } else if (s >= 0) {
            long long id = socket_accept(sockets[s].fd, problem);
            if (id) {
                *blen = (size_t)sprintf(body, "%lld", id);
            } else if (!*problem) {
                park_fd(sockets[s].fd, POLLIN, sockets[s].wants);
                *later = 1;
            }
        }
    } else if (!strncmp(spec, "read ", 5)) {
        int s = socket_named(spec, len, 5, &rest, problem);
        char *after = NULL;
        long most = s >= 0 ? strtol(rest, &after, 10) : 0;
        long long wait = s >= 0 ? atoll(after) : 0;
        if (s >= 0 && (sockets[s].listening || most < 1)) {
            *problem = "read is asked of a connection, with how many "
                       "bytes at most";
        } else if (s >= 0 && !socket_ready(s) && wait > 0 &&
                   sockets[s].until && now_ms() >= sockets[s].until) {
            sockets[s].until = 0;
            body[0] = '2';
            *blen = 1;
        } else if (s >= 0 && !socket_ready(s)) {
            if (wait > 0 && !sockets[s].until)
                sockets[s].until = now_ms() + wait;
            if (sockets[s].owed && now_ms() >= sockets[s].owed) {
                sockets[s].owed = 0;
                sockets[s].wants = 1; /* it took too long to wait for */
            }
            park_fd(sockets[s].fd, POLLIN, sockets[s].wants);
            *later = 1;
        } else if (s >= 0) {
            sockets[s].until = 0;
            if (most > READ_MOST)
                most = READ_MOST;
            char *bigger = realloc(body, (size_t)most + 1);
            if (!bigger) {
                *problem = "out of memory";
            } else {
                body = bigger;
                ssize_t got;
                do
                    got = read(sockets[s].fd, body + 1, (size_t)most);
                while (got < 0 && errno == EINTR);
                if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    park_fd(sockets[s].fd, POLLIN, sockets[s].wants);
                    *later = 1;
                } else {
                    /* An end that came apart is an end. */
                    body[0] = got > 0 ? '1' : '0';
                    *blen = 1 + (got > 0 ? (size_t)got : 0);
                }
            }
        }
    } else if (!strncmp(spec, "write ", 6)) {
        int s = socket_named(spec, len, 6, &rest, problem);
        if (s >= 0 && (sockets[s].listening || *rest != '\n')) {
            *problem = "write is asked of a connection: its number, a "
                       "line's end, the bytes";
        } else if (s >= 0) {
            size_t count = len - (size_t)(rest + 1 - spec);
            int fits = socket_write(s, rest + 1, count, problem);
            if (fits)
                *blen = (size_t)sprintf(body, "%lu", (unsigned long)count);
            else if (!*problem)
                *later = 1;
        }
    } else if (!strncmp(spec, "end ", 4)) {
        int s = socket_named(spec, len, 4, &rest, problem);
        if (s >= 0)
            shutdown(sockets[s].fd, SHUT_WR);
    } else if (!strncmp(spec, "wait ", 5)) {
        int s = socket_named(spec, len, 5, &rest, problem);
        if (s >= 0 && (rest[0] != ' ' || rest[1] < '0' || rest[1] > '2')) {
            *problem = "wait is asked with a socket and 0, 1 or 2";
        } else if (s >= 0) {
            long long millis = atoll(rest + 2);
            sockets[s].wants = rest[1] - '0';
            sockets[s].owed = sockets[s].wants == 2 && millis > 0
                                  ? now_ms() + millis
                                  : 0;
        }
    } else if (!strncmp(spec, "close ", 6)) {
        int s = socket_named(spec, len, 6, &rest, problem);
        if (s >= 0)
            socket_close(s);
    } else {
        *problem = "the socket port is asked to listen, connect, accept, "
                   "read, write, wait, end or close";
    }
    free(spec);
    if (*problem || *later) {
        free(body);
        return NULL;
    }
    return body;
}

/* --------------------------------------------------------- the random port */

/* The host offers the port `randomPort`, and the top level an object
 * `random` that asks it (lib/random.skep). Asked a number from 1 to 4096 it
 * answers so many bytes nobody can guess, from the machine. */
static int random_port;

static char *random_bytes(const char *text, size_t len, size_t *blen,
                          const char **problem)
{
    size_t n = 0;
    for (size_t i = 0; i < len && n <= 4096; i++)
        n = text[i] >= '0' && text[i] <= '9' ? n * 10 + (size_t)(text[i] - '0')
                                             : 4097;
    char *body = n >= 1 && n <= 4096 ? malloc(n) : NULL;
    FILE *in = body ? fopen("/dev/urandom", "rb") : NULL;
    int ok = in && fread(body, 1, n, in) == n;
    if (in)
        fclose(in);
    if (!ok) {
        *problem = body ? "the machine has nothing random to give"
                        : "it is asked for 1 to 4096 bytes";
        free(body);
        return NULL;
    }
    *blen = n;
    return body;
}

/* ---------------------------------------------------- the environment port */

static int leaving; /* the environment has asked for the program to end */
static int at_prompt; /* and it is one that has nothing to run */
static int leave_status; /* and with what status, if it said */
static int run_failed; /* and a statement of it failed */
static const char *run_text_now; /* the text, while the environment may ask for it */
static size_t run_text_len;

/*
 * The host offers the port `environmentPort`, and the top level an object
 * `environment` that asks it. Asked "save FILE", it writes the whole
 * environment to that file, the asking turn included, and answers "saved". A
 * program that is later started from the file goes on from the same place, and
 * there the answer is "resumed": so code can tell which of the two it
 * is. Saving is something done, not something learned, so it is done for
 * real under --replay too.
 *
 * Asked "exit", the program is to end when the statement that is
 * running has been run: a file is read no further, a prompt stops
 * asking, a served environment stops serving. "exit N" is the same with N as
 * the program's status, which is how a tool says that something failed.
 *
 * Asked "exiting", it answers 1 if the program has been asked to end
 * and 0 if not.
 *
 * Asked "settled", it answers nothing, and not at once: when the environment
 * has nothing left to do but wait, for this answer, for a socket or for
 * input. A prompt asks it between running a statement and showing what
 * the statement answered, so that what followed from the statement in
 * this vat and in others has happened, and been printed, by then.
 *
 * What runs a file's text in the environment (kernel/runner.skep) asks five
 * more. "text" is answered with the text the host was told to run, or with
 * none if it is running none.
 * "next" is "settled" with an answer: 1 if the next statement is
 * to be run, 0 if the program has been asked to end, or if this program
 * started no such reader, which is then one that was reading when the
 * environment was saved by another. "report TEXT" puts TEXT on standard error:
 * it is how the environment says what went wrong to whoever runs the program.
 * "failed" makes the program's status 1, unless it leaves with another.
 * "statement 1" says that the turn the first vat is in is a statement
 * the runner runs, and "statement 0" that it is over: of such a turn,
 * if the vat keeps it, the runner says what there is to say (host_halted).
 */
static int env_port; /* its number, or 0 before it is added */
#define NO_ASKER UINT64_MAX

/* NULL, or what went wrong. */
static const char *save_env(const char *path, uint64_t asker)
{
    void *bytes;
    size_t n = skep_env_save(env, asker, &bytes);
    if (!n)
        return "the environment cannot be saved at this point";
    FILE *out = fopen(path, "wb");
    int ok = out && fwrite(bytes, 1, n, out) == n;
    if (out && fclose(out) != 0)
        ok = 0;
    free(bytes);
    return ok ? NULL : "the file could not be written";
}

static void serve_env(SkepVat *vat, const char *text, size_t len)
{
    char path[1024];
    if (len >= 4 && memcmp(text, "exit", 4) == 0 &&
        (len == 4 || (len <= 8 && text[4] == ' '))) {
        int status = 0;
        for (size_t i = 5; i < len; i++) {
            if (text[i] < '0' || text[i] > '9')
                status = 256;
            else if (status < 256)
                status = status * 10 + (text[i] - '0');
        }
        if (len == 5 || status > 255) {
            skep_reply_error(vat, "a program's status is from 0 to 255");
            return;
        }
        leaving = 1;
        leave_status = status;
        skep_reply(vat, "", 0);
        return;
    }
    if (len == 7 && memcmp(text, "exiting", 7) == 0) {
        skep_reply(vat, leaving ? "1" : "0", 1);
        return;
    }
    if (len == 6 && memcmp(text, "failed", 6) == 0) {
        run_failed = 1;
        skep_reply(vat, "", 0);
        return;
    }
    if (len == 4 && memcmp(text, "text", 4) == 0) {
        /* None, to a reader that another program left in the environment, or
         * that a journal cut short brought back before it had asked:
         * with nothing to read, it ends. */
        skep_reply(vat, run_text_now ? run_text_now : "",
                   run_text_now ? run_text_len : 0);
        return;
    }
    if (len == 11 && memcmp(text, "statement ", 10) == 0) {
        statement_turn = text[10] == '1';
        skep_reply(vat, "", 0);
        return;
    }
    if (len >= 7 && memcmp(text, "report ", 7) == 0) {
        pthread_mutex_lock(&pool.say);
        fflush(stdout);
        fwrite(text + 7, 1, len - 7, stderr);
        pthread_mutex_unlock(&pool.say);
        skep_reply(vat, "", 0);
        return;
    }
    if (len <= 5 || memcmp(text, "save ", 5) != 0) {
        skep_reply_error(vat, "the environment port is asked 'save FILE', "
                              "'exit', 'exit N', 'exiting', 'settled', "
                              "'text', 'next', 'report TEXT', 'failed' "
                              "or 'statement N'");
    } else if (len - 5 >= sizeof path) {
        skep_reply_error(vat, "that file name is too long");
    } else {
        /* The request lies in the vat's memory, which saving moves. */
        memcpy(path, text + 5, len - 5);
        path[len - 5] = '\0';
        const char *problem = save_env(path, (uint64_t)skep_vat_id(vat));
        if (problem)
            skep_reply_error(vat, problem);
        else
            skep_reply(vat, "saved", 5);
    }
}

/* ------------------------------------------------------------- the journal */

/*
 * --journal FILE keeps a journal: each entry the environment hands over is put
 * at the end of the file and passed on to the operating system at once.
 * If the file holds entries already they are applied first, so that the
 * same command, given again after the program stopped without warning,
 * goes on from where the journal ends. --rerun FILE only applies one, up
 * to the entry --until names. --show-journal FILE lists one.
 */
static FILE *journal_out;
static char *read_file(const char *path, size_t *len);

static void host_journal(void *ud, const void *bytes, size_t len)
{
    (void)ud;
    if (!journal_out)
        return;
    fwrite(bytes, 1, len, journal_out);
    fflush(journal_out);
}

/* Put a journal in again. A call that ran on several threads is run again
 * on as many, however many the environment is to have afterwards. */
static long put_in_again(const char *bytes, size_t n, long until, size_t *whole,
                         char *err, size_t errlen)
{
    SkepJournalEntry e;
    size_t pos = 0;
    int wanted = pool.wanted;
    while (skep_journal_next(bytes, n, &pos, &e))
        if (!strcmp(skep_journal_kind(e.kind), "order") &&
            e.vat - 1 > pool.wanted && e.vat <= MOST_THREADS)
            pool.wanted = e.vat - 1;
    long applied = skep_journal_replay(env, bytes, n, until, whole, err,
                                       errlen);
    if (pool.wanted != wanted) {
        pool_end();
        pool.wanted = wanted;
    }
    return applied;
}

static int show_journal(const char *path)
{
    static const char *const ended[] = {"done", "yield", "error", "wait"};
    size_t len, pos = 0;
    char *bytes = read_file(path, &len);
    if (!bytes) {
        fprintf(stderr, "skep: cannot read %s\n", path);
        return 1;
    }
    SkepJournalEntry e;
    long n = 0;
    while (skep_journal_next(bytes, len, &pos, &e)) {
        char after[48] = "", text[64];
        if (e.ran)
            snprintf(after, sizeof after, "%llu fuel, %s",
                     (unsigned long long)e.fuel, ended[e.status]);
        size_t k = 0;
        for (size_t i = 0; i < e.len && k + 4 < sizeof text; i++) {
            unsigned char ch = (unsigned char)e.text[i];
            if (ch <= 32 && (k == 0 || text[k - 1] == ' '))
                continue; /* line ends, and what indents the next line */
            text[k++] = ch < 32 ? ' ' : (char)ch;
            if (k + 4 == sizeof text && i + 1 < e.len) {
                memcpy(text + k, "...", 3);
                k += 3;
                break;
            }
        }
        text[k] = 0;
        printf("%4ld  %-20s %-8s ", ++n, after, skep_journal_kind(e.kind));
        if (!strcmp(skep_journal_kind(e.kind), "check"))
            printf("       state %016llx\n", (unsigned long long)e.sum);
        else if (!strcmp(skep_journal_kind(e.kind), "port"))
            printf("vat %-2d %s is port %lld\n", e.vat, text,
                   (long long)e.code);
        else if (!strcmp(skep_journal_kind(e.kind), "order"))
            printf("       %llu slices on up to %d thread%s, %s\n",
                   (unsigned long long)e.sum, e.vat, e.vat == 1 ? "" : "s",
                   e.code >= 0 && e.code <= SKEP_WAIT ? ended[e.code] : "?");
        else
            printf("vat %-2d %s\n", e.vat, text);
    }
    if (pos < len)
        printf("      and %lu bytes of an entry that was cut short\n",
               (unsigned long)(len - pos));
    free(bytes);
    return 0;
}

/* Answer the request a waiting vat has made. */
/* Answer the request a vat waits with. Returns 0 if it cannot be
 * answered yet, and the vat is left waiting (a socket with nothing to
 * read: see the socket port). */
/* Vats found waiting to hear that the environment has settled, in the look
 * at the waiting vats that is under way. */
static int settlers;

static int is_settled(const char *text, size_t len)
{
    return (len == 7 && memcmp(text, "settled", 7) == 0) ||
           (len == 4 && memcmp(text, "next", 4) == 0);
}

/* What the environment's own runner and prompt ask the environment port: none
 * of it is a reply of a model's. */
static int is_runners(const char *text, size_t len)
{
    return (len == 7 && memcmp(text, "exiting", 7) == 0) ||
           (len == 6 && memcmp(text, "failed", 6) == 0) ||
           (len == 4 && memcmp(text, "text", 4) == 0) ||
           (len == 11 && memcmp(text, "statement ", 10) == 0) ||
           (len >= 7 && memcmp(text, "report ", 7) == 0);
}

/* Is this something the console port is asked about the terminal? */
static int is_terminal(const char *text, size_t len)
{
    static const char *const all[] = {"terminal", "width",     "raw",
                                      "cooked",   "keys",      "keys raw",
                                      "keys line", "prompt",   NULL};
    for (int i = 0; all[i]; i++)
        if (len == strlen(all[i]) && memcmp(text, all[i], len) == 0)
            return 1;
    return len > 6 && memcmp(text, "error ", 6) == 0;
}

static SkepEnv *env;

static void show_request(const char *text, size_t len)
{
    fputs("--- request\n", stdout);
    fwrite(text, 1, len, stdout);
    if (len && text[len - 1] != '\n')
        fputc('\n', stdout);
    fputs("---\n", stdout);
}

/* Are vats that ask the model left waiting for it? Not when what it says
 * comes from a recording, nor when it goes into one. */
static int model_apart(void)
{
    return model.port && !model.replay && !model.record;
}

static int readable(FILE *f)
{
    struct pollfd p = {fileno(f), POLLIN, 0};
    return poll(&p, 1, 0) > 0;
}

static void asked_drop(int i)
{
    model.asked[i] = model.asked[--model.count];
}

/*
 * Look over what is asked of the model, before the vats that wait are
 * looked at one by one: note who asks anew, let go of what a vat asked
 * that has ended since, and give the requests nobody works on to drivers
 * that are free, the one that was asked first to the first.
 */
static void model_attend(void)
{
    SkepVat *v = NULL;
    model.out = model.none = 0;
    if (!model_apart())
        return;
    for (int i = 0; i < model.count; i++)
        model.asked[i].seen = 0;
    while ((v = skep_env_waiting_after(env, v)) != NULL) {
        int port, i = 0;
        const char *text;
        size_t len;
        if (!skep_request(v, &port, &text, &len) || port != model.port)
            continue;
        while (i < model.count && model.asked[i].vat != skep_vat_id(v))
            i++;
        if (i == model.count) {
            if (model.count == model.room) {
                int room = model.room ? model.room * 2 : 16;
                Asked *more = realloc(model.asked, (size_t)room * sizeof *more);
                if (!more)
                    continue; /* it is noted at a later look */
                model.asked = more;
                model.room = room;
            }
            model.asked[model.count++] =
                (Asked){skep_vat_id(v), -1, 1, model.turn++};
            if (model.show)
                show_request(text, len);
        }
        model.asked[i].seen = 1;
    }
    for (int i = model.count - 1; i >= 0; i--) {
        Asked *a = &model.asked[i];
        if (a->seen)
            continue;
        if (a->driver >= 0) {
            /* Its answer is still to come, and is for nobody. */
            Driver *d = &model.driver[a->driver];
            int is_error;
            size_t n;
            if (!readable(d->from))
                continue;
            char *body = read_frame(d->from, &is_error, &n);
            if (!body)
                stop_driver(d);
            free(body);
            d->busy = 0;
        }
        asked_drop(i);
    }
    for (;;) {
        int first = -1, d = 0;
        for (int i = 0; i < model.count; i++)
            if (model.asked[i].driver < 0 && model.asked[i].seen &&
                (first < 0 || model.asked[i].turn < model.asked[first].turn))
                first = i;
        /* One that runs and is free, or else a place for one more. */
        while (d < model.drivers &&
               !(model.driver[d].from && !model.driver[d].busy))
            d++;
        if (d == model.drivers)
            for (d = 0; d < model.drivers && model.driver[d].from;)
                d++;
        if (first < 0 || d == model.drivers)
            return;
        if (!model.driver[d].from && start_driver(&model.driver[d]) != 0) {
            stop_driver(&model.driver[d]);
            model.none = 1;
            for (d = 0; d < model.drivers; d++)
                if (model.driver[d].from)
                    model.none = 0;
            return;
        }
        while ((v = skep_env_waiting_after(env, v)) != NULL)
            if (skep_vat_id(v) == model.asked[first].vat) {
                int port;
                const char *text;
                size_t len;
                skep_request(v, &port, &text, &len);
                write_frame(model.driver[d].to, "ask", text, len);
                break;
            }
        model.driver[d].busy = 1;
        model.asked[first].driver = d;
        v = NULL;
    }
}

/* Answer a vat that asked the model, if its driver has: 1 if so, and 0 if
 * the vat is left waiting. */
static int model_answer(SkepVat *vat)
{
    int i = 0, is_error = 0;
    size_t n = 0;
    while (i < model.count && model.asked[i].vat != skep_vat_id(vat))
        i++;
    if (i < model.count && model.asked[i].driver < 0 && model.none) {
        asked_drop(i);
        skep_reply_error(vat, "the driver cannot be started");
        return 1;
    }
    if (i == model.count || model.asked[i].driver < 0) {
        model.out++; /* until a driver is free */
        return 0;
    }
    Driver *d = &model.driver[model.asked[i].driver];
    if (!readable(d->from)) {
        model.out++;
        park_fd(fileno(d->from), POLLIN, -1);
        return 0;
    }
    char *body = read_frame(d->from, &is_error, &n);
    asked_drop(i);
    d->busy = 0;
    if (!body) {
        stop_driver(d);
        skep_reply_error(vat, "the driver stopped answering");
    } else if (is_error) {
        skep_reply_error(vat, body);
    } else {
        skep_reply(vat, body, n);
    }
    free(body);
    return 1;
}

static int serve(SkepVat *vat)
{
    int port, is_error = 0, later = 0;
    const char *text;
    size_t len, blen = 0;
    char *body = NULL;
    const char *problem = NULL;
    asking_vat = vat;
    skep_request(vat, &port, &text, &len);

    /* What the terminal and the environment itself are asked is no reply of a
     * model's: it is not shown as a request, not taken from a
     * recording and not put in one. */
    if (port == env_port && is_settled(text, len)) {
        settlers++; /* answered when the environment has settled */
        return 0;
    }
    if (port == env_port && is_runners(text, len)) {
        serve_env(vat, text, len);
        return 1;
    }
    if (port == console_port && is_terminal(text, len)) {
        body = console_line(text, len, &blen, &problem, &later);
        if (later)
            return 0;
        if (problem)
            skep_reply_error(vat, problem);
        else
            skep_reply(vat, body, blen);
        free(body);
        return 1;
    }
    if (port == model.port && model_apart())
        return model_answer(vat);
    if (model.show)
        show_request(text, len);
    if (port == env_port) {
        serve_env(vat, text, len);
        return 1;
    }
    if (model.replay) {
        body = read_frame(model.replay, &is_error, &blen);
        if (!body)
            problem = "the recording has no reply left for this request";
    } else if (port == clock_port) {
        body = clock_now(&blen);
        if (!body)
            problem = "the clock could not be read";
    } else if (port == process_port) {
        const char *rest;
        int s;
#define ASKED(w) (len > sizeof(w) - 1 && !memcmp(text, w, sizeof(w) - 1))
        if (ASKED("start ")) {
            body = program_start(text + 6, len - 6, &blen, &problem);
        } else if (ASKED("read ") || ASKED("write ") || ASKED("end ") ||
                   ASKED("close ") || ASKED("wait ")) {
            body = socket_ask(text, len, &blen, &problem, &later);
        } else if (ASKED("stop ")) {
            s = socket_named(text, len, 5, &rest, &problem);
            if (s >= 0 && sockets[s].pid) {
                sockets[s].told = 1;
                if (program_end(sockets[s].pid))
                    sockets[s].pid = 0;
            }
            if (s >= 0)
                body = nothing(&blen, &problem);
        } else {
            body = process_run(text, len, &blen, &problem);
        }
#undef ASKED
        if (later)
            return 0;
    } else if (port == console_port) {
        body = console_line(text, len, &blen, &problem, &later);
        if (later)
            return 0;
    } else if (port == random_port) {
        body = random_bytes(text, len, &blen, &problem);
    } else if (port == file_port) {
        body = file_ask(text, len, &blen, &problem);
    } else if (port == socket_port) {
        body = socket_ask(text, len, &blen, &problem, &later);
        if (later)
            return 0;
    } else if (port != model.port) {
        problem = "nothing is attached to this port";
    } else {
        Driver *d = &model.driver[0];
        if (!d->from && start_driver(d) != 0) {
            problem = "the driver cannot be started";
        } else {
            write_frame(d->to, "ask", text, len);
            body = read_frame(d->from, &is_error, &blen);
            if (!body) {
                stop_driver(d);
                problem = "the driver stopped answering";
            }
        }
    }
    if (problem) {
        skep_reply_error(vat, problem);
        return 1;
    }
    if (model.record)
        write_frame(model.record, is_error ? "error" : "reply", body, blen);
    if (is_error)
        skep_reply_error(vat, body);
    else
        skep_reply(vat, body, blen);
    free(body);
    return 1;
}

/*
 * A look at the vats that wait begins with one question to the machine, for all
 * that was `parked` at the last: what has not come is noted, and is not asked
 * of each socket again until the look is over.
 */
static void look_begin(void)
{
    if (!parked_count || poll(parked, (nfds_t)parked_count, 0) < 0)
        return;
    for (int k = 0; k < parked_count; k++)
        for (int i = 0; !parked[k].revents && i < SOCKETS_MOST; i++)
            if (sockets[i].fd && sockets[i].fd == parked[k].fd)
                sockets[i].quiet |= parked[k].events;
}

static void look_end(void)
{
    for (int i = 0; i < SOCKETS_MOST; i++)
        sockets[i].quiet = 0;
}

/*
 * The vats that were left waiting for a socket, or a model, when they were last
 * looked at. To look again is to ask the machine, and when the environment only came
 * back because its fuel ran out there is hardly anything new: so then it is
 * done once in a millisecond at most, and if the machine is slow to say, so
 * much less often that it takes a tenth of the time. (With `--fuel 7` it was
 * nearly all the time there was, and where asking is slow nobody was served
 * any more.) When a vat has asked for something all are looked at, since the
 * next chance may be a whole slice away. What a vat asked is noted with it, as
 * far as it takes to tell one request from the next: one that asks anew is
 * answered at once.
 */
typedef struct {
    int vat;
    const char *text;
    size_t len;
    unsigned long sum;
} Left;
static Left left_waiting[PARKED_MOST];
static int left_count;
static long long left_due; /* when all of them are looked at again, in
                              microseconds */

static long long now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static Left left_as(SkepVat *v, const char *text, size_t len)
{
    Left l = {skep_vat_id(v), text, len, 5381};
    for (size_t i = 0; i < len && i < 32; i++)
        l.sum = l.sum * 33 + (unsigned char)text[i];
    return l;
}

static int was_left(const Left *l)
{
    for (int i = 0; i < left_count; i++)
        if (left_waiting[i].vat == l->vat && left_waiting[i].text == l->text &&
            left_waiting[i].len == l->len && left_waiting[i].sum == l->sum)
            return 1;
    return 0;
}

/*
 * Run the environment until nothing is left to do: the turn just prepared in
 * the main vat, and every turn in any vat that follows from it. Requests are
 * answered as they come up. Returns SKEP_ERROR if the prepared turn failed,
 * having reported it unless `quiet`.
 *
 * A vat that waits for a socket with nothing to read yet is left waiting.
 * When that is all that is left, and the main vat is not one of them,
 * this is over: the statement has been run, and those vats are in the
 * background (`parked` says what for). A vat that waits for a model, or
 * no longer than so long, is waited for. While the main vat itself waits
 * for a socket this waits with it.
 */
static int run_threads = 1; /* --threads, when the environment runs on them */

static SkepStatus run_to_end(SkepVat *vat, int64_t fuel, int quiet)
{
    SkepStatus result = SKEP_DONE;
    for (;;) {
        /* The fuel of a call is spent by all its threads together: a
         * call is to last as long on several as it does on one. */
        SkepStatus st = skep_env_run(env, fuel * run_threads);
        /*
         * A vat that asks is answered as soon as it has asked: the environment
         * says SKEP_WAIT there and then. One that asked for what a
         * socket does not have yet is left waiting, and is looked at
         * again when another asks, and when a call's worth of fuel is
         * spent and it is time to (`left_due`): so what arrives from
         * outside gets in while other vats compute.
         */
        if (st == SKEP_WAIT || st == SKEP_YIELD) {
            SkepVat *asking = NULL;
            int answered = 0, main_waits = 0;
            long long began = now_us();
            int all = st == SKEP_WAIT || began >= left_due;
            if (all) {
                look_begin();
                left_count = 0;
                parked_count = parked_kept = parked_owed = 0;
            }
            settlers = 0;
            if (all)
                model_attend();
            while ((asking = skep_env_waiting_after(env, asking)) != NULL) {
                int port = 0;
                const char *text = "";
                size_t len = 0;
                skep_request(asking, &port, &text, &len);
                int outside = port != 0 &&
                              (port == socket_port ||
                               (port == model.port && model_apart()));
                Left l = left_as(asking, text, outside ? len : 0);
                if (!all && outside && was_left(&l))
                    continue;
                if (serve(asking)) {
                    answered++;
                    continue;
                }
                if (asking == vat)
                    main_waits = 1;
                if (outside && left_count < PARKED_MOST)
                    left_waiting[left_count++] = l;
            }
            if (all) {
                look_end();
                long long ended = now_us(), rest = 9 * (ended - began);
                left_due = ended + (rest < 1000 ? 1000 : rest > 100000 ? 100000 : rest);
            }
            if (st == SKEP_WAIT && !answered && skep_env_idle(env)) {
                /* At a prompt, leaving is not put off by what might come. */
                int going = leaving && at_prompt;
                if (!going && (model.out || deadline_counts() || parked_owed)) {
                    /* A model answers in the end, and a read that waits
                     * for so long and no longer comes to an end, so what
                     * waits for either is not at rest: a statement is
                     * over when it has, unlike one that left a vat at a
                     * socket. So is what somebody said is waited for. */
                    wait_parked();
                    continue;
                }
                if (settlers) {
                    /* Nothing can go on but what waits: that is what
                     * these were waiting to hear. */
                    while ((asking = skep_env_waiting_after(env, asking)) !=
                           NULL) {
                        int port;
                        const char *text;
                        size_t len;
                        if (skep_request(asking, &port, &text, &len) &&
                            port == env_port && is_settled(text, len)) {
                            /* A reader is told whether to go on: not
                             * when the program is to end, and not when
                             * the text it reads is one that another
                             * program was running when the environment was
                             * saved. */
                            if (len == 4)
                                skep_reply(asking,
                                           !leaving && running ? "1" : "0",
                                           1);
                            else
                                skep_reply(asking, "", 0);
                        }
                    }
                    continue;
                }
                /* Nothing can go on but what waits for a socket or for
                 * input. */
                if (!main_waits || going)
                    return result;
                wait_parked();
            }
        } else if (st == SKEP_ERROR) {
            if (!quiet)
                report(vat);
            result = SKEP_ERROR;
        } else if (st == SKEP_DONE) {
            return result;
        }
    }
}

/*
 * Have the environment do something of the host's asking: start its runner,
 * its prompt, the other end of a served environment (kernel/host.skep). Two
 * texts at most go with the message; the first that is NULL ends them. Returns
 * 0 if the turn came to its end. What the environment is given to run, it runs
 * itself.
 */
static int tell(SkepVat *vat, const char *selector, const char *a,
                const char *b, int64_t fuel)
{
    const char *texts[2] = {a, b};
    if (!skep_send(vat, selector, texts, !a ? 0 : !b ? 1 : 2)) {
        report(vat);
        return 1;
    }
    return run_to_end(vat, fuel, 0) == SKEP_ERROR || skep_error(vat)[0] != 0;
}

/* --------------------------------------------------- an environment served */

/*
 * `--serve PATH` keeps the environment up and listens at PATH, a socket of
 * this machine's; `--ask PATH` is the other end. What goes over it is frames:
 * a line with a word and a count, then that many bytes.
 *
 *     eval 5\n3 + 4        ->   ok 2\n7\n
 *
 * Both ends are Skep code: lib/serve.skep, which says what the requests
 * are, and lib/prompt.skep for `--ask`. Here is the starting of each.
 */

static int write_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return 0;
        p += w;
        n -= (size_t)w;
    }
    return 1;
}

/*
 * Run a text at the top level: a file's, or what followed -e. The environment
 * does that itself (kernel/runner.skep), and trusts the text as the kernel
 * is trusted, because it was the host that was told to run it. The text is
 * asked for through the environment port, and has to stay where it is for as
 * long as the program runs. Returns 0 if every statement came to its end.
 */
static int run_text(SkepVat *vat, const char *text, size_t len, int64_t fuel,
                    int echo, int keep_going)
{
    size_t i = 0;
    while (i < len && (text[i] == ' ' || text[i] == '\t' ||
                       text[i] == '\n' || text[i] == '\r'))
        i++;
    if (i == len)
        return 0; /* nothing to run, and nothing is started for it */
    const char *how = echo && keep_going ? "ek" : echo ? "e" : keep_going ? "k" : "";
    running = 1;
    run_text_now = text;
    run_text_len = len;
    int failed = tell(vat, "run:how:", how, NULL, fuel);
    return failed || run_failed;
}

static int local_address(const char *path, struct sockaddr_un *a)
{
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    if (strlen(path) >= sizeof a->sun_path)
        return 0;
    strcpy(a->sun_path, path);
    return 1;
}

/* A connection to the environment served at `path`, or -1. */
static int ask_open(const char *path)
{
    struct sockaddr_un a;
    if (!local_address(path, &a))
        return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Send one request and show the answer. Returns 0 if it was `ok`. */
static volatile sig_atomic_t serve_over;

static void on_serve_signal(int sig)
{
    (void)sig;
    serve_over = 1;
}

/*
 * Keep the environment up at `path` until told to stop. Returns 0 if it could.
 *
 * The serving is Skep code (lib/serve.skep): vats that wait at a socket
 * and an evaluator in the main vat. What is left here is to say so, to
 * go on running the environment for as long as it serves, and to take the
 * socket's name away afterwards.
 */
static int serve_at(SkepVat *vat, const char *path, int64_t fuel)
{
    int other = ask_open(path);
    if (other >= 0) {
        close(other);
        fprintf(stderr, "skep: an environment is already served at %s\n", path);
        return 1;
    }
    struct sigaction act;
    memset(&act, 0, sizeof act);
    act.sa_handler = on_serve_signal;
    sigaction(SIGINT, &act, NULL);
    sigaction(SIGTERM, &act, NULL);
    int failed = tell(vat, "serve:at:", path, NULL, fuel);
    while (!failed && !leaving && !serve_over && parked_kept > 0) {
        if (wait_parked() < 0)
            continue; /* a signal: the loop looks at serve_over */
        run_to_end(vat, fuel, 0);
    }
    if (!failed)
        unlink(path);
    return failed;
}

static char *read_file(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    size_t cap = 1 << 16, n = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (!buf) {
            fclose(fp);
            return NULL;
        }
        size_t got = fread(buf + n, 1, cap - n, fp);
        n += got;
        if (n < cap)
            break;
        cap *= 2;
        buf = realloc(buf, cap);
    }
    fclose(fp);
    *len = n;
    return buf;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: skep [options] [file.skep]\n"
            "  -e CODE        run CODE and print each result\n"
            "  --version      print which Skep this is, and stop\n"
            "  --fuel N       sends and loop turns per run slice (default 100000)\n"
            "  --threads N    run the vats on up to N threads (default 1, and\n"
            "                 then the order of turns is the same on every run)\n"
            "  --slice N      with --threads: fuel a thread runs a vat for before\n"
            "                 others may have it (default 20000; small for tests)\n"
            "  --heap BYTES   initial heap size (default 1048576)\n"
            "  --gc-stress    collect on every allocation\n"
            "  --gc-stress-boot  and while the built-in objects are made\n"
            "  --keep-going   continue a file after a runtime error\n"
            "  --driver CMD   run CMD and attach it as the port `model`\n"
            "  --drivers N    have up to N of it answer at once (default 4)\n"
            "  --replay FILE  answer `model` and the clock from a recording\n"
"  --serve PATH   keep the environment up and answer at PATH, a socket of this\n"
"                 machine's, until asked to stop (after a file or -e, if\n"
"                 one is given)\n"
"  --ask PATH     speak to the environment served at PATH: with -e or a file,\n"
"                 have it run that; with neither, be a prompt for it;\n"
"                 with --stop, end it\n"
"  --save FILE    when done, write the whole environment to FILE\n"
"  --load FILE    start from an image written with --save or `environment save:`\n"
"  --journal FILE keep a journal of what enters the environment in FILE; if it\n"
"                 holds one already, go on from where that ends\n"
"  --rerun FILE   apply a journal first, without adding to it\n"
"  --until N      with --rerun: stop after entry N\n"
"  --show-journal FILE  list a journal's entries\n"
"  --verify       check every method the compiler makes before it may run\n"
"  --no-verify    check no method (none is checked yet without --verify)\n"
"  --kernel FILE  make the built-in objects from a kernel compiled by\n"
"                 tools/kernel.skep; do not use the boot image\n"
"  --write-boot FILE  write the built-in objects as a boot image, and stop\n"
            "  --record FILE  write each reply the port gets to FILE\n"
            "  --show-requests  print what is asked of the port\n"
            "  --stats        print VM statistics on exit\n");
}

int main(int argc, char **argv)
{
    SkepConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.host.write = host_write;
    cfg.host.unhandled = host_unhandled;
    cfg.host.halted = host_halted;
    cfg.host.seal = host_seal;
    int64_t fuel = 100000;
    int stats = 0, failed = 0, keep_going = 0, version = 0;
    const char *file = NULL, *code = NULL;
    const char *driver = NULL, *replay = NULL, *record = NULL;
    model.drivers = 4;
    const char *write_boot = NULL, *kernel = NULL, *save = NULL, *load = NULL;
    const char *journal = NULL, *rerun = NULL;
    const char *serve_path = NULL, *ask_path = NULL;
    int ask_stop = 0;
    long until = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--gc-stress")) {
            cfg.gc_stress = 1;
        } else if (!strcmp(argv[i], "--gc-stress-boot")) {
            cfg.gc_stress = 2;
        } else if (!strcmp(argv[i], "--stats")) {
            stats = 1;
        } else if (!strcmp(argv[i], "--fuel") && i + 1 < argc) {
            fuel = strtoll(argv[++i], NULL, 10);
            if (fuel < 1)
                fuel = 1;
        } else if (!strcmp(argv[i], "--threads") && i + 1 < argc) {
            cfg.threads = atoi(argv[++i]);
            if (cfg.threads < 1)
                cfg.threads = 1;
            if (cfg.threads > MOST_THREADS)
                cfg.threads = MOST_THREADS;
        } else if (!strcmp(argv[i], "--slice") && i + 1 < argc) {
            cfg.slice = strtoll(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--heap") && i + 1 < argc) {
            cfg.heap_bytes = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--keep-going")) {
            keep_going = 1;
        } else if (!strcmp(argv[i], "--driver") && i + 1 < argc) {
            driver = argv[++i];
        } else if (!strcmp(argv[i], "--drivers") && i + 1 < argc) {
            model.drivers = atoi(argv[++i]);
            if (model.drivers < 1 || model.drivers > DRIVERS_MOST) {
                fprintf(stderr, "skep: --drivers takes a number from 1 to %d\n",
                        DRIVERS_MOST);
                return 2;
            }
        } else if (!strcmp(argv[i], "--write-boot") && i + 1 < argc) {
            write_boot = argv[++i];
        } else if (!strcmp(argv[i], "--kernel") && i + 1 < argc) {
            kernel = argv[++i];
        } else if (!strcmp(argv[i], "--serve") && i + 1 < argc) {
            serve_path = argv[++i];
        } else if (!strcmp(argv[i], "--ask") && i + 1 < argc) {
            ask_path = argv[++i];
        } else if (!strcmp(argv[i], "--stop")) {
            ask_stop = 1;
        } else if (!strcmp(argv[i], "--save") && i + 1 < argc) {
            save = argv[++i];
        } else if (!strcmp(argv[i], "--verify")) {
            cfg.verify = 1;
        } else if (!strcmp(argv[i], "--no-verify")) {
            cfg.verify = -1;
        } else if (!strcmp(argv[i], "--load") && i + 1 < argc) {
            load = argv[++i];
        } else if (!strcmp(argv[i], "--journal") && i + 1 < argc) {
            journal = argv[++i];
            cfg.host.journal = host_journal;
        } else if (!strcmp(argv[i], "--rerun") && i + 1 < argc) {
            rerun = argv[++i];
        } else if (!strcmp(argv[i], "--until") && i + 1 < argc) {
            until = strtol(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--show-journal") && i + 1 < argc) {
            return show_journal(argv[++i]);
        } else if (!strcmp(argv[i], "--replay") && i + 1 < argc) {
            replay = argv[++i];
        } else if (!strcmp(argv[i], "--record") && i + 1 < argc) {
            record = argv[++i];
        } else if (!strcmp(argv[i], "--show-requests")) {
            model.show = 1;
        } else if (!strcmp(argv[i], "-e") && i + 1 < argc) {
            code = argv[++i];
        } else if (!strcmp(argv[i], "--version")) {
            /* The version is Skep's to say (kernel/environment.skep). */
            version = 1;
            code = "('skep ' , environment version) printLine";
        } else if (argv[i][0] == '-') {
            usage();
            return 2;
        } else {
            /* The file to run. What follows it is for the program in
             * it, options and all (the console port, "arguments"). */
            file = argv[i];
            script_file = argv[i];
            script_args = argv + i + 1;
            script_argc = argc - i - 1;
            break;
        }
    }

    /* With nothing to run, this program is a prompt: the environment's own
     * (lib/prompt.skep), which is given the terminal. */
    prompting = !code && !file && !serve_path && !ask_stop;

    /* Also when the environment is to run on one thread: a journal that is put
     * in again may have been kept on several (put_in_again). */
    cfg.host.lock = host_lock;
    cfg.host.unlock = host_unlock;
    cfg.host.wait = host_wait;
    cfg.host.wake = host_wake;
    cfg.host.helpers = host_helpers;
    cfg.host.rest = host_rest;
    pool.wanted = cfg.threads > 1 ? cfg.threads - 1 : 0;
    run_threads = pool.wanted + 1;
    atexit(pool_end);

    /* The built-in objects come ready made inside the program, as the
     * boot image the build wrote. */
    char *kernel_text = NULL; /* what was read is needed only to start */
    if (kernel) {
        cfg.kernel = kernel_text = read_file(kernel, &cfg.kernel_len);
        if (!cfg.kernel) {
            fprintf(stderr, "skep: cannot read %s\n", kernel);
            return 1;
        }
    } else if (skep_boot_len) {
        cfg.boot = skep_boot;
        cfg.boot_len = skep_boot_len;
    } else if (skep_seed_len) {
        cfg.kernel = skep_seed;
        cfg.kernel_len = skep_seed_len;
    }
    char err[1024];
    env = skep_env_new(&cfg, err, sizeof err);
    free(kernel_text);
    if (!env) {
        fprintf(stderr, "skep: cannot start: %s\n", err);
        return 1;
    }
    if (write_boot) {
        void *bytes;
        size_t n = skep_boot_image(env, &bytes);
        FILE *out = fopen(write_boot, "wb");
        int ok = out && fwrite(bytes, 1, n, out) == n;
        if (out && fclose(out) != 0)
            ok = 0;
        free(bytes);
        skep_env_free(env);
        if (!ok)
            fprintf(stderr, "skep: cannot write %s\n", write_boot);
        return ok ? 0 : 1;
    }
    uint64_t asker_id = NO_ASKER;
    if (load) {
        FILE *in = fopen(load, "rb");
        char *bytes = NULL;
        size_t n = 0, cap = 0, got;
        if (in) {
            do {
                cap = cap ? cap * 2 : 1 << 20;
                bytes = realloc(bytes, cap);
                if (!bytes)
                    break;
                got = fread(bytes + n, 1, cap - n, in);
                n += got;
            } while (got > 0);
            fclose(in);
        }
        if (!in || !bytes ||
            !skep_env_restore(env, bytes, n, &asker_id, err, sizeof err)) {
            fprintf(stderr, "skep: cannot load %s: %s\n", load,
                    in && bytes ? err : "the file could not be read");
            free(bytes);
            skep_env_free(env);
            return 1;
        }
        free(bytes);
    }
    /* A journal is applied before anything else enters the environment: one
     * that is only rerun, or the one that is being kept, if it has
     * entries from a run before this one. */
    long replayed = -1;
    const char *first = rerun ? rerun : journal;
    if (first) {
        size_t n = 0, whole = 0;
        char *bytes = read_file(first, &n);
        if (!bytes && rerun) {
            fprintf(stderr, "skep: cannot read %s\n", rerun);
            skep_env_free(env);
            return 1;
        }
        if (bytes && n > 0) {
            replayed = put_in_again(bytes, n, rerun ? until : 0, &whole, err,
                                    sizeof err);
            fflush(stdout);
            if (replayed < 0) {
                fprintf(stderr, "skep: cannot rerun %s: %s\n", first, err);
                free(bytes);
                skep_env_free(env);
                return 1;
            }
            if (!rerun && whole < n) {
                /* The last entry was cut short: the program stopped while
                 * writing it. What it held never took effect. */
                FILE *out = fopen(journal, "wb");
                if (!out || fwrite(bytes, 1, whole, out) != whole ||
                    fclose(out) != 0) {
                    fprintf(stderr, "skep: cannot write %s\n", journal);
                    return 1;
                }
            }
        }
        free(bytes);
    }
    if (journal) {
        journal_out = fopen(journal, "ab");
        if (!journal_out || !skep_journal_begin(env)) {
            fprintf(stderr, "skep: cannot keep a journal in %s\n", journal);
            return 1;
        }
    }
    SkepVat *vat = skep_env_main(env);

    if (replay && !(model.replay = fopen(replay, "r"))) {
        fprintf(stderr, "skep: cannot read %s\n", replay);
        return 1;
    }
    if (record && !(model.record = fopen(record, "w"))) {
        fprintf(stderr, "skep: cannot write %s\n", record);
        return 1;
    }
    model.command = driver;
    if (record)
        model.drivers = 1;
    if (driver && !replay && start_driver(&model.driver[0]) != 0) {
        fprintf(stderr, "skep: cannot start the driver\n");
        return 1;
    }
    /* An environment read from a file has its ports already, under the numbers
     * they had. A new one is given them, and the objects that ask them. */
    if (driver || replay) {
        model.port = skep_port_find(vat, "model");
        if (!model.port)
            model.port = skep_port_add(vat, "model");
    }
    struct {
        const char *name;
        int *port;
    } given[] = {
        {"clockPort", &clock_port},     {SKEP_ENVIRONMENT_PORT, &env_port},
        {"processPort", &process_port}, {"consolePort", &console_port},
        {"filePort", &file_port},       {"socketPort", &socket_port},
        {"randomPort", &random_port},
    };
    int added = 0;
    for (size_t i = 0; i < sizeof given / sizeof given[0]; i++) {
        *given[i].port = skep_port_find(vat, given[i].name);
        if (!*given[i].port) {
            *given[i].port = skep_port_add(vat, given[i].name);
            added = 1;
        }
    }
    if (added && tell(vat, "begin:", NULL, NULL, fuel))
        failed = 1;
    /* Writing to a socket whose other end has gone is an error for the
     * Skep code that wrote, not the end of this program. */
    signal(SIGPIPE, SIG_IGN);
    if (load && replayed < 0) {
        /* The turn that asked for the environment to be saved is told that it
         * is now going on from the file. With a journal it is not: the
         * journal holds what it was told the first time. */
        SkepVat *asker =
            asker_id == NO_ASKER ? NULL : skep_env_vat(env, (int)asker_id);
        int port;
        const char *text;
        size_t len;
        if (asker && skep_request(asker, &port, &text, &len) &&
            port == env_port)
            skep_reply(asker, "resumed", 7);
    }
    /* Whatever was under way when the environment was saved, or when the
     * journal ends, is brought to its end. But `--rerun FILE -e ""` is the
     * journal and no more, the environment as the run left it: one that goes
     * on asks for what it was waiting for, and is answered by this machine
     * now. */
    int no_more = replayed >= 0 && code && !*code;
    if ((load || replayed >= 0) && !no_more &&
        run_to_end(vat, fuel, 0) == SKEP_ERROR)
        failed = 1;

    if (ask_path) {
        /* The other end of --serve. That is Skep code too, in an environment
         * of this program's own: a text to have run there, a file of
         * it, the word to stop, or a prompt. */
        failed = ask_stop ? tell(vat, "stop:at:", ask_path, NULL, fuel)
                 : code   ? tell(vat, "ask:at:eval:", ask_path, code, fuel)
                 : file   ? tell(vat, "ask:at:file:", ask_path, file, fuel)
                          : tell(vat, "ask:at:", ask_path, NULL, fuel);
    } else if (no_more) {
        /* It is there to be saved, or for what it printed. */
    } else if (code) {
        failed = run_text(vat, code, strlen(code), fuel, !version, keep_going);
    } else if (file) {
        size_t len;
        char *src = read_file(file, &len);
        if (!src) {
            fprintf(stderr, "skep: cannot read %s\n", file);
            skep_env_free(env);
            return 1;
        }
        failed = run_text(vat, src, len, fuel, 0, keep_going);
        run_text_now = NULL;
        free(src);
    } else if (!serve_path) {
        /* The prompt is Skep code. It is started, and the environment is kept
         * going for as long as its terminal waits for something to be
         * typed; it says when to leave. */
        at_prompt = 1;
        if (leaving) {
            /* One that came with the environment has been and is over. */
        } else if (!skep_send(vat, "prompt:", NULL, 0)) {
            fprintf(stderr, "skep: this program has the kernel alone, and "
                            "the prompt is a library: give it a file to "
                            "run, or -e\n");
            failed = 2;
        } else {
            failed = run_to_end(vat, fuel, 0) == SKEP_ERROR ||
                     skep_error(vat)[0] != 0;
        }
        while (!failed && !leaving && parked_kept > 0) {
            if (wait_parked() < 0)
                continue;
            run_to_end(vat, fuel, 0);
        }
    }
    if (serve_path && serve_at(vat, serve_path, fuel))
        failed = 1;
    /* A program that left vats waiting for sockets goes on for as long
     * as they wait: a server is such a program. (After a prompt or a
     * served environment, leaving is leaving.) */
    while ((code || file) && !ask_path && !serve_path && !leaving &&
           parked_kept > 0) {
        if (wait_parked() < 0)
            continue;
        run_to_end(vat, fuel, 0);
    }

    if (stats) {
        SkepStats st;
        skep_env_stats(env, &st);
        fflush(stdout);
        fprintf(stderr, "started %s\n",
                skep_env_booted(env) ? "from the boot image"
                                         : "by compiling the kernel");
        fprintf(stderr,
                "collections %llu, sends %llu, cache hits %llu, "
                "bytecodes %llu, yields %llu, "
                "allocated %llu bytes, heap %lu of %lu bytes, "
                "vats %llu, turns %llu, messages %llu\n",
                (unsigned long long)st.gc_count,
                (unsigned long long)st.sends,
                (unsigned long long)st.cache_hits,
                (unsigned long long)st.instructions,
                (unsigned long long)st.yields,
                (unsigned long long)st.allocated_bytes,
                (unsigned long)st.heap_used, (unsigned long)st.heap_size,
                (unsigned long long)st.vats, (unsigned long long)st.turns,
                (unsigned long long)st.messages);
    }
    if (save) {
        const char *problem = save_env(save, NO_ASKER);
        if (problem) {
            fprintf(stderr, "skep: cannot save %s: %s\n", save, problem);
            failed = 1;
        }
    }
    skep_env_free(env);
    if (journal_out)
        fclose(journal_out);
    stop_drivers();
    stop_programs();
    if (!failed && run_failed)
        failed = 1;
    return failed ? failed : leave_status;
}

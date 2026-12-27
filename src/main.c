/*
 * main.c - the command-line host: a REPL and a file runner.
 *
 * This file is the only place that talks to the operating system. It runs
 * the image in slices of fuel and answers the requests its vats make.
 *
 * It is also the only file that needs more than C99: starting a driver
 * process uses POSIX pipes, editing a line at the prompt uses the POSIX
 * terminal interface, and running the image on several threads uses POSIX
 * threads. A host without any of them can leave them out and still answer
 * ports from a recording or from its own code, on one thread.
 */
#define _POSIX_C_SOURCE 200809L

#include "skep.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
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

/* ---------------------------------------------------------------- threads */

/*
 * What the VM is lent to run an image on several threads (SkepHost in
 * skep.h): one lock with a way to wait on it, and a pool of helper
 * threads, made the first time there is work for them and kept until the
 * program ends. Between two calls of `helpers` they sleep.
 */
static struct {
    pthread_mutex_t lock; /* the image's */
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

static void host_helpers(void *ud, void (*work)(void *), void *arg)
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
    pthread_mutex_unlock(&pool.own);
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
}

static void report(SkepVat *vat)
{
    fflush(stdout);
    fprintf(stderr, "error: %s\n%s", skep_error(vat), skep_trace(vat));
}

/* Set while results are being printed (the REPL and -e): a broken promise
 * that is itself the result is about to be shown, so it is not also
 * reported. */
static int echoing;

/* An error with no one left to take it: see SkepHost in skep.h. */
static void host_unhandled(void *ud, int vat, const char *message,
                           const char *trace, int is_result)
{
    (void)ud;
    if (is_result && echoing)
        return;
    pthread_mutex_lock(&pool.say);
    fflush(stdout);
    fprintf(stderr, "unhandled error in vat %d: %s\n%s", vat, message, trace);
    pthread_mutex_unlock(&pool.say);
}

/*
 * A vat kept a turn that an error stopped: see SkepHost in skep.h. For the
 * statement the host is running, the error itself is about to be reported;
 * what is noted here is that there is a turn to look at.
 */
enum { KEPT_NOT, KEPT_ERROR, KEPT_STEP };
static int kept_statement;

/* What the vats share is made read-only, so that a mistake in the VM stops
 * here and does not reach another vat. */
static void host_seal(void *ud, void *mem, size_t len, int on)
{
    (void)ud;
    mprotect(mem, len, on ? PROT_READ : PROT_READ | PROT_WRITE);
}

static void host_halted(void *ud, int vat, const char *message,
                        const char *trace, int host_turn, int stepped)
{
    (void)ud;
    pthread_mutex_lock(&pool.say);
    if (host_turn) {
        kept_statement = stepped ? KEPT_STEP : KEPT_ERROR;
        pthread_mutex_unlock(&pool.say);
        return;
    }
    fflush(stdout);
    if (stepped)
        fprintf(stderr, "vat %d stopped at a step\n%s", vat, trace);
    else
        fprintf(stderr, "vat %d halted: %s\n%s", vat, message, trace);
    pthread_mutex_unlock(&pool.say);
}

/* ------------------------------------------------------------ the model port */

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
 */
static struct {
    int port;      /* the model port's number, or 0 if there is none */
    FILE *to, *from;
    pid_t pid;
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
    int header = 0, done = 0;
    while (!done && (got = getline(&line, &cap, f)) >= 0) {
        while (got > 0 && (line[got - 1] == '\n' || line[got - 1] == '\r'))
            line[--got] = 0;
        if (!header) {
            if (got == 0)
                continue;
            if (strcmp(line, "reply") != 0 && strcmp(line, "error") != 0)
                break;
            *is_error = line[0] == 'e';
            header = 1;
            continue;
        }
        if (strcmp(line, ".") == 0) {
            done = 1;
            break;
        }
        const char *text = line[0] == '.' ? line + 1 : line;
        size_t l = strlen(text);
        if (n + l + 2 > bcap) {
            bcap = (n + l + 2) * 2;
            body = realloc(body, bcap);
            if (!body)
                break;
        }
        if (n)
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

static int start_driver(const char *command)
{
    int in[2], out[2];
    if (pipe(in) != 0 || pipe(out) != 0)
        return -1;
    model.pid = fork();
    if (model.pid < 0)
        return -1;
    if (model.pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        close(in[0]);
        close(in[1]);
        close(out[0]);
        close(out[1]);
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    model.to = fdopen(in[1], "w");
    model.from = fdopen(out[0], "r");
    signal(SIGPIPE, SIG_IGN); /* a dead driver is reported as an error */
    return model.to && model.from ? 0 : -1;
}

static void stop_driver(void)
{
    if (model.to)
        fclose(model.to);
    if (model.from)
        fclose(model.from);
    if (model.pid > 0)
        waitpid(model.pid, NULL, 0);
    if (model.replay)
        fclose(model.replay);
    if (model.record)
        fclose(model.record);
}

/* The boot image the build put into the program, or nothing (see the
 * Makefile). */
extern const char skep_boot[];
extern const size_t skep_boot_len;

/* --------------------------------------------------------- the clock port */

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

/* ------------------------------------------------------- the process port */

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

/* ------------------------------------------------------- the console port */

/*
 * The host offers the port `consolePort`, and the top level an object
 * `console` that asks it (lib/os.skep). Asked "line", it answers the next
 * line of this program's standard input after a 1, without the line's
 * end, or a 0 when there are no more. What the program has printed is
 * sent on first, so that whoever is at the other end has seen it: a
 * program that is spoken to through a pipe needs nothing else.
 */
static int console_port; /* its number, or 0 before it is added */

static char *console_line(const char *text, size_t len, size_t *blen,
                          const char **problem)
{
    if (len != 4 || memcmp(text, "line", 4) != 0) {
        *problem = "the console port is asked 'line'";
        return NULL;
    }
    fflush(stdout);
    size_t cap = 256, n = 1;
    char *body = malloc(cap);
    int c = EOF;
    while (body && (c = getchar()) != EOF && c != '\n') {
        if (n + 1 >= cap) {
            char *bigger = realloc(body, cap *= 2);
            if (!bigger) {
                free(body);
                body = NULL;
                break;
            }
            body = bigger;
        }
        body[n++] = (char)c;
    }
    if (!body) {
        *problem = "out of memory";
        return NULL;
    }
    body[0] = c == EOF && n == 1 ? '0' : '1';
    *blen = body[0] == '0' ? 1 : n;
    return body;
}

/* -------------------------------------------------------- the socket port */

/*
 * The host offers the port `socketPort`, and the top level an object
 * `sockets` that asks it (lib/net.skep). A socket is known to Skep code by
 * a number the host gives it. The requests:
 *
 *     listen unix PATH            N        a socket of this machine's
 *     listen tcp HOST PORT        N PORT   PORT 0 asks for any that is free
 *     connect unix PATH           N
 *     connect tcp HOST PORT       N
 *     accept N                    M        the next one to connect to N
 *     read N MOST                 1BYTES   as many as are there, at most
 *                                          MOST; 0 when the other end has
 *                                          closed
 *     write N<line end>BYTES      COUNT    all of them
 *     close N                     (nothing)
 *
 * `accept` and `read` are the two that can find nothing to answer with
 * yet. The vat that asked is then left waiting, as a vat waits for any
 * port, and the others run: what is waited for is noted in `parked`, and
 * the request is looked at again when the socket has something. So a vat
 * that reads from a socket waits by itself, and a server is a vat that
 * accepts and one vat for each connection.
 */
enum { SOCKETS_MOST = 256, READ_MOST = 65536 };

static int socket_port; /* its number, or 0 before it is added */
static struct {
    int fd; /* 0 when the number is free: no socket is standard input */
    int listening;
} sockets[SOCKETS_MOST];

/* What the vats that were left waiting wait for. */
static struct pollfd parked[SOCKETS_MOST];
static int parked_count;

static int socket_new(int fd, int listening)
{
    for (int i = 0; i < SOCKETS_MOST; i++)
        if (!sockets[i].fd) {
            sockets[i].fd = fd;
            sockets[i].listening = listening;
            return i + 1;
        }
    close(fd);
    return 0;
}

/* The socket a request names after its first word, or -1 with the
 * problem set. `rest` is left after the number. */
static int socket_named(const char *text, size_t len, size_t word,
                        const char **rest, const char **problem)
{
    char number[16];
    size_t n = 0;
    while (word + n < len && n + 1 < sizeof number &&
           text[word + n] >= '0' && text[word + n] <= '9') {
        number[n] = text[word + n];
        n++;
    }
    number[n] = 0;
    int id = atoi(number);
    if (n == 0 || id < 1 || id > SOCKETS_MOST || !sockets[id - 1].fd) {
        *problem = "that socket is not open";
        return -1;
    }
    *rest = text + word + n;
    return id - 1;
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

static int socket_ready(int fd)
{
    struct pollfd p;
    p.fd = fd;
    p.events = POLLIN;
    p.revents = 0;
    return poll(&p, 1, 0) > 0;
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
    if (!strncmp(spec, "listen ", 7) || !strncmp(spec, "connect ", 8)) {
        int listening = spec[0] == 'l';
        const char *where = spec + (listening ? 7 : 8);
        struct sockaddr_storage a;
        socklen_t alen = 0;
        int fd = -1, id = 0;
        if (socket_address(where, &a, &alen, problem)) {
            fd = socket(a.ss_family, SOCK_STREAM, 0);
            if (fd >= 0 && listening && a.ss_family == AF_INET) {
                int on = 1;
                setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
            }
            if (fd >= 0 && listening && a.ss_family == AF_UNIX)
                unlink(where + 5); /* what an earlier listener left */
            mode_t mask = umask(077); /* a path is its owner's alone */
            int ok = fd >= 0 &&
                     (listening
                          ? bind(fd, (struct sockaddr *)&a, alen) == 0 &&
                                listen(fd, 16) == 0
                          : connect(fd, (struct sockaddr *)&a, alen) == 0);
            umask(mask);
            if (!ok) {
                *problem = listening ? "cannot listen there"
                                     : "cannot connect there";
                if (fd >= 0)
                    close(fd);
            } else if (!(id = socket_new(fd, listening))) {
                *problem = "too many sockets are open";
            } else if (listening && a.ss_family == AF_INET) {
                alen = sizeof a;
                getsockname(fd, (struct sockaddr *)&a, &alen);
                *blen = (size_t)sprintf(
                    body, "%d %d", id,
                    ntohs(((struct sockaddr_in *)&a)->sin_port));
            } else {
                *blen = (size_t)sprintf(body, "%d", id);
            }
        }
    } else if (!strncmp(spec, "accept ", 7)) {
        int s = socket_named(spec, len, 7, &rest, problem);
        if (s >= 0 && !sockets[s].listening) {
            *problem = "that socket does not listen";
        } else if (s >= 0 && !socket_ready(sockets[s].fd)) {
            parked[parked_count].fd = sockets[s].fd;
            parked[parked_count++].events = POLLIN;
            *later = 1;
        } else if (s >= 0) {
            int fd = accept(sockets[s].fd, NULL, NULL);
            int id = fd >= 0 ? socket_new(fd, 0) : 0;
            if (!id)
                *problem = fd >= 0 ? "too many sockets are open"
                                   : "nobody could be accepted";
            else
                *blen = (size_t)sprintf(body, "%d", id);
        }
    } else if (!strncmp(spec, "read ", 5)) {
        int s = socket_named(spec, len, 5, &rest, problem);
        long most = s >= 0 ? atol(rest) : 0;
        if (s >= 0 && (sockets[s].listening || most < 1)) {
            *problem = "read is asked of a connection, with how many "
                       "bytes at most";
        } else if (s >= 0 && !socket_ready(sockets[s].fd)) {
            parked[parked_count].fd = sockets[s].fd;
            parked[parked_count++].events = POLLIN;
            *later = 1;
        } else if (s >= 0) {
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
                /* An end that came apart is an end. */
                body[0] = got > 0 ? '1' : '0';
                *blen = 1 + (got > 0 ? (size_t)got : 0);
            }
        }
    } else if (!strncmp(spec, "write ", 6)) {
        int s = socket_named(spec, len, 6, &rest, problem);
        if (s >= 0 && (sockets[s].listening || *rest != '\n')) {
            *problem = "write is asked of a connection: its number, a "
                       "line's end, the bytes";
        } else if (s >= 0) {
            size_t count = len - (size_t)(rest + 1 - spec);
            if (!write_all(sockets[s].fd, rest + 1, count))
                *problem = "the other end is gone";
            else
                *blen = (size_t)sprintf(body, "%lu", (unsigned long)count);
        }
    } else if (!strncmp(spec, "close ", 6)) {
        int s = socket_named(spec, len, 6, &rest, problem);
        if (s >= 0) {
            close(sockets[s].fd);
            sockets[s].fd = 0;
        }
    } else {
        *problem = "the socket port is asked to listen, connect, accept, "
                   "read, write or close";
    }
    free(spec);
    if (*problem || *later) {
        free(body);
        return NULL;
    }
    return body;
}

/* --------------------------------------------------------- the image port */

/*
 * The host offers the port `imagePort`, and the top level an object
 * `image` that asks it. Asked "save FILE", it writes the whole image to
 * that file, the asking turn included, and answers "saved". A program
 * that is later started from the file goes on from the same place, and
 * there the answer is "resumed": so code can tell which of the two it
 * is. Saving is something done, not something learned, so it is done for
 * real under --replay too.
 */
static SkepImage *image;
static int image_port; /* its number, or 0 before it is added */
#define NO_ASKER UINT64_MAX

/* NULL, or what went wrong. */
static const char *save_image(const char *path, uint64_t asker)
{
    void *bytes;
    size_t n = skep_image_save(image, asker, &bytes);
    if (!n)
        return "the image cannot be saved at this point";
    FILE *out = fopen(path, "wb");
    int ok = out && fwrite(bytes, 1, n, out) == n;
    if (out && fclose(out) != 0)
        ok = 0;
    free(bytes);
    return ok ? NULL : "the file could not be written";
}

static void serve_image(SkepVat *vat, const char *text, size_t len)
{
    char path[1024];
    if (len <= 5 || memcmp(text, "save ", 5) != 0) {
        skep_reply_error(vat, "the image port is asked 'save FILE'");
    } else if (len - 5 >= sizeof path) {
        skep_reply_error(vat, "that file name is too long");
    } else {
        /* The request lies in the vat's memory, which saving moves. */
        memcpy(path, text + 5, len - 5);
        path[len - 5] = '\0';
        const char *problem = save_image(path, (uint64_t)skep_vat_id(vat));
        if (problem)
            skep_reply_error(vat, problem);
        else
            skep_reply(vat, "saved", 5);
    }
}

/* ------------------------------------------------------------ the journal */

/*
 * --journal FILE keeps a journal: each entry the image hands over is put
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
        else if (!strcmp(skep_journal_kind(e.kind), "halts"))
            printf("vat %-2d %s\n", e.vat, e.code ? "on" : "off");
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
static int serve(SkepVat *vat)
{
    int port, is_error = 0, later = 0;
    const char *text;
    size_t len, blen = 0;
    char *body = NULL;
    const char *problem = NULL;
    skep_request(vat, &port, &text, &len);

    if (model.show) {
        fputs("--- request\n", stdout);
        fwrite(text, 1, len, stdout);
        if (len && text[len - 1] != '\n')
            fputc('\n', stdout);
        fputs("---\n", stdout);
    }
    if (port == image_port) {
        serve_image(vat, text, len);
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
        body = process_run(text, len, &blen, &problem);
    } else if (port == console_port) {
        body = console_line(text, len, &blen, &problem);
    } else if (port == socket_port) {
        body = socket_ask(text, len, &blen, &problem, &later);
        if (later)
            return 0;
    } else if (port != model.port) {
        problem = "nothing is attached to this port";
    } else {
        write_frame(model.to, "ask", text, len);
        body = read_frame(model.from, &is_error, &blen);
        if (!body)
            problem = "the driver stopped answering";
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

static SkepImage *image;
static int hinting; /* at the prompt: show a statement's turn that is kept */
static int stopped; /* KEPT_*: how the statement just run was kept, if it was */

/*
 * Run the image until nothing is left to do: the turn just prepared in the
 * main vat, and every turn in any vat that follows from it. Requests are
 * answered as they come up. Returns SKEP_ERROR if the prepared turn failed,
 * having reported it unless `quiet`.
 *
 * A vat that waits for a socket with nothing to read yet is left waiting.
 * When that is all that is left, and the main vat is not one of them,
 * this is over: the statement has been run, and those vats are in the
 * background (`parked` says what for). While the main vat itself waits
 * for a socket this waits with it.
 */
static int run_threads = 1; /* --threads, when the image runs on them */

static SkepStatus run_to_end(SkepVat *vat, int64_t fuel, int quiet)
{
    SkepStatus result = SKEP_DONE;
    for (;;) {
        /* The fuel of a call is spent by all its threads together: a
         * call is to last as long on several as it does on one. */
        SkepStatus st = skep_image_run(image, fuel * run_threads);
        if (st == SKEP_WAIT) {
            SkepVat *asking = NULL;
            int answered = 0, main_waits = 0;
            parked_count = 0;
            while ((asking = skep_image_waiting_after(image, asking)) != NULL) {
                if (serve(asking))
                    answered++;
                else if (asking == vat)
                    main_waits = 1;
            }
            if (!answered) {
                if (!main_waits)
                    return result;
                poll(parked, (nfds_t)parked_count, -1);
            }
        } else if (st == SKEP_ERROR) {
            /* A turn that was kept is shown by the image itself at the
             * prompt (show_halted). A step that reached its stop is not an
             * error anywhere. */
            stopped = quiet ? KEPT_NOT : kept_statement;
            kept_statement = KEPT_NOT;
            if (!quiet && stopped != KEPT_STEP && !(stopped && hinting))
                report(vat);
            result = SKEP_ERROR;
        } else if (st == SKEP_DONE) {
            return result;
        }
    }
}

/*
 * A statement's turn has been kept, by an error or at the end of a step.
 * What the prompt says about it is not decided here: the image is asked,
 * with `haltedReport`, which the kernel defines and anyone at the prompt
 * can redefine. If that cannot be had, the error is reported the plain way.
 */
static void show_halted(SkepVat *vat, int64_t fuel, int how)
{
    static const char ask[] = "haltedReport";
    char error[512], trace[2048];
    size_t pos = 0, n = 0;
    snprintf(error, sizeof error, "%s", skep_error(vat));
    snprintf(trace, sizeof trace, "%s", skep_trace(vat));
    int halts = skep_halts_on_error(vat);
    skep_halt_on_error(vat, 0);
    int ok = skep_compile_next(vat, ask, sizeof ask - 1, &pos) > 0 &&
             run_to_end(vat, fuel, 1) != SKEP_ERROR;
    skep_halt_on_error(vat, halts);
    const char *text = ok ? skep_result_text(vat, &n) : NULL;
    if (text) {
        fwrite(text, 1, n, stdout);
    } else if (how == KEPT_ERROR) {
        fflush(stdout);
        fprintf(stderr, "error: %s\n%s", error, trace);
    }
}

/* Run every statement in src. Returns 0 if all of them succeeded. */
static int run_source(SkepVat *vat, const char *src, size_t len, int64_t fuel,
                      int echo, int stop_on_error)
{
    size_t pos = 0;
    int failed = 0;
    echoing = echo;
    for (;;) {
        int r = skep_compile_next(vat, src, len, &pos);
        if (r == 0)
            break;
        if (r < 0)
            report(vat);
        if (r >= 0 && run_to_end(vat, fuel, 0) == SKEP_ERROR && stopped) {
            int how = stopped;
            stopped = KEPT_NOT;
            if (hinting)
                show_halted(vat, fuel, how);
            if (how == KEPT_STEP)
                continue; /* it stopped where it was told to */
            failed = 1;
            if (stop_on_error)
                break;
            continue;
        } else if (r < 0 || skep_error(vat)[0]) {
            failed = 1;
            if (r < 0 || stop_on_error)
                break;
            continue;
        }
        if (!echo)
            continue;
        /* An error in printing the result is not one to keep the turn of. */
        int halts = skep_halts_on_error(vat);
        skep_halt_on_error(vat, 0);
        SkepStatus st = skep_begin_print(vat);
        if (st == SKEP_YIELD)
            st = run_to_end(vat, fuel, 1);
        skep_halt_on_error(vat, halts);
        if (st == SKEP_ERROR) {
            /* The result's printString failed. That is routine for an
             * object such as `traits integer`, which defines printString
             * for the values that inherit from it and is not one of them.
             * Show the plain form; sending printString by hand still
             * shows the error. */
            skep_describe_result(vat);
        }
        size_t n;
        const char *text = skep_result_text(vat, &n);
        if (text) {
            fwrite(text, 1, n, stdout);
            fputc('\n', stdout);
        }
    }
    return failed;
}

/* ----------------------------------------------------------- an image served */

/*
 * `--serve PATH` keeps the image up and listens at PATH, a socket of this
 * machine's; `--ask PATH` is the other end. What goes over it is frames:
 * a line with a word and a count, then that many bytes.
 *
 *     eval 5\n3 + 4        ->   ok 2\n7\n
 *
 * `eval` is the one thing a server is asked for the image's sake: its
 * bytes are run as the prompt would run them, and the answer's bytes are
 * what the prompt would have shown, after `ok` or, if a statement failed,
 * `error`. Everything else there is to do with an image (looking into an
 * object, defining a method, going back to a turn that was kept) is Skep
 * code, and is asked for by evaluating it. `stop` ends the server.
 */
enum { ASK_MOST = 16 * 1024 * 1024, ASK_CLIENTS = 32 };

static int ask_fd = -1; /* --ask: the server that statements are sent to */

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

static int read_all(int fd, char *p, size_t n)
{
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return 0;
        p += r;
        n -= (size_t)r;
    }
    return 1;
}

static int send_frame(int fd, const char *word, const char *body, size_t n)
{
    char head[48];
    int h = snprintf(head, sizeof head, "%s %lu\n", word, (unsigned long)n);
    return write_all(fd, head, (size_t)h) && write_all(fd, body, n);
}

/* The next frame's bytes, with a 0 after them, and its word; NULL if the
 * other end has gone or sent something else. */
static char *recv_frame(int fd, char *word, size_t cap, size_t *n)
{
    char head[48];
    size_t h = 0;
    for (;;) {
        if (h + 1 >= sizeof head || !read_all(fd, head + h, 1))
            return NULL;
        if (head[h] == '\n')
            break;
        h++;
    }
    head[h] = 0;
    char *space = strchr(head, ' ');
    if (!space || (size_t)(space - head) >= cap)
        return NULL;
    *space = 0;
    char *end;
    unsigned long count = strtoul(space + 1, &end, 10);
    if (end == space + 1 || *end || count > ASK_MOST)
        return NULL;
    char *body = malloc(count + 1);
    if (!body || !read_all(fd, body, count)) {
        free(body);
        return NULL;
    }
    body[count] = 0;
    strcpy(word, head);
    *n = count;
    return body;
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

/* A connection to the image served at `path`, or -1. */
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
static int ask(const char *word, const char *src, size_t len)
{
    char answer[16];
    size_t n;
    if (!send_frame(ask_fd, word, src, len)) {
        fprintf(stderr, "skep: the image no longer answers\n");
        exit(1);
    }
    char *text = recv_frame(ask_fd, answer, sizeof answer, &n);
    if (!text) {
        fprintf(stderr, "skep: the image no longer answers\n");
        exit(1);
    }
    fwrite(text, 1, n, stdout);
    fflush(stdout);
    free(text);
    return strcmp(answer, "ok") != 0;
}

/*
 * What is printed while a request is answered goes to the one who asked.
 * Everything the host and the image print goes to this process's two
 * outputs, from many places; so for that long the two are a file, which
 * is then read back.
 */
static struct {
    FILE *file;
    int out, err;
} kept_output;

static int capture_begin(void)
{
    fflush(stdout);
    fflush(stderr);
    kept_output.file = tmpfile();
    if (!kept_output.file)
        return 0;
    kept_output.out = dup(STDOUT_FILENO);
    kept_output.err = dup(STDERR_FILENO);
    dup2(fileno(kept_output.file), STDOUT_FILENO);
    dup2(fileno(kept_output.file), STDERR_FILENO);
    return 1;
}

static char *capture_end(size_t *len)
{
    fflush(stdout);
    fflush(stderr);
    dup2(kept_output.out, STDOUT_FILENO);
    dup2(kept_output.err, STDERR_FILENO);
    close(kept_output.out);
    close(kept_output.err);
    long size = 0;
    char *text = NULL;
    if (fseek(kept_output.file, 0, SEEK_END) == 0)
        size = ftell(kept_output.file);
    if (size < 0)
        size = 0;
    rewind(kept_output.file);
    text = malloc((size_t)size + 1);
    if (text)
        size = (long)fread(text, 1, (size_t)size, kept_output.file);
    fclose(kept_output.file);
    *len = text ? (size_t)size : 0;
    return text;
}

static volatile sig_atomic_t serve_over;

static void on_serve_signal(int sig)
{
    (void)sig;
    serve_over = 1;
}

/* Answer one request from a client. Returns 0 if the client has gone. */
static int answer(SkepVat *vat, int fd, int64_t fuel)
{
    char word[16];
    size_t n;
    char *body = recv_frame(fd, word, sizeof word, &n);
    if (!body)
        return 0;
    int alive;
    if (!strcmp(word, "eval")) {
        size_t len = 0;
        char *text = NULL;
        int failed = 1;
        if (capture_begin()) {
            failed = run_source(vat, body, n, fuel, 1, 1);
            text = capture_end(&len);
        }
        alive = send_frame(fd, failed ? "error" : "ok", text ? text : "", len);
        free(text);
    } else if (!strcmp(word, "stop")) {
        serve_over = 1;
        alive = send_frame(fd, "ok", "", 0);
    } else {
        const char *no = "a server is asked to eval or to stop\n";
        alive = send_frame(fd, "error", no, strlen(no));
    }
    free(body);
    return alive;
}

/* Keep the image up at `path` until told to stop. Returns 0 if it could. */
static int serve_at(SkepVat *vat, const char *path, int64_t fuel)
{
    struct sockaddr_un a;
    if (!local_address(path, &a)) {
        fprintf(stderr, "skep: %s is too long a name for a socket\n", path);
        return 1;
    }
    int other = ask_open(path);
    if (other >= 0) {
        close(other);
        fprintf(stderr, "skep: an image is already served at %s\n", path);
        return 1;
    }
    unlink(path); /* what a server that did not end well left behind */
    int door = socket(AF_UNIX, SOCK_STREAM, 0);
    mode_t mask = umask(077); /* the socket is its owner's alone */
    int bound = door >= 0 && bind(door, (struct sockaddr *)&a, sizeof a) == 0;
    umask(mask);
    if (!bound || listen(door, 8) != 0) {
        fprintf(stderr, "skep: cannot serve at %s: %s\n", path,
                strerror(errno));
        if (door >= 0)
            close(door);
        return 1;
    }
    struct sigaction act;
    memset(&act, 0, sizeof act);
    act.sa_handler = on_serve_signal;
    sigaction(SIGINT, &act, NULL);
    sigaction(SIGTERM, &act, NULL);
    signal(SIGPIPE, SIG_IGN);
    skep_halt_on_error(vat, 1);
    hinting = 1;

    struct pollfd fds[1 + ASK_CLIENTS + SOCKETS_MOST];
    int clients = 0;
    fds[0].fd = door;
    fds[0].events = POLLIN;
    while (!serve_over) {
        /* The image's own sockets too: vats that wait for them go on
         * between requests. */
        int waited = parked_count, woke = 0;
        memcpy(fds + 1 + clients, parked, (size_t)waited * sizeof *parked);
        if (poll(fds, (nfds_t)(1 + clients + waited), -1) < 0)
            continue; /* a signal: the loop looks at serve_over */
        for (int i = 0; i < waited; i++)
            woke |= fds[1 + clients + i].revents;
        if (woke)
            run_to_end(vat, fuel, 0);
        for (int i = 1; i <= clients && !serve_over; i++) {
            if (!fds[i].revents)
                continue;
            if (!answer(vat, fds[i].fd, fuel)) {
                close(fds[i].fd);
                fds[i--] = fds[clients--];
            }
        }
        if (fds[0].revents & POLLIN) {
            int fd = accept(door, NULL, NULL);
            if (fd >= 0 && clients == ASK_CLIENTS)
                close(fd);
            else if (fd >= 0) {
                fds[++clients].fd = fd;
                fds[clients].events = POLLIN;
                fds[clients].revents = 0;
            }
        }
    }
    for (int i = 1; i <= clients; i++)
        close(fds[i].fd);
    close(door);
    unlink(path);
    return 0;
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

/* True when every bracket, string and comment in the text is closed. */
static int is_complete(const char *s, size_t n)
{
    int depth = 0;
    for (size_t i = 0; i < n; i++) {
        char ch = s[i];
        if (ch == '\'' || ch == '"') {
            for (i++; i < n && s[i] != ch; i++)
                if (ch == '\'' && s[i] == '\\')
                    i++;
            if (i >= n)
                return 0;
        } else if (ch == '(' || ch == '[' || ch == '{') {
            depth++;
        } else if (ch == ')' || ch == ']' || ch == '}') {
            depth--;
        }
    }
    return depth <= 0;
}

/* ------------------------------------------------------- the line editor */

/*
 * At a terminal the prompt is a one-line editor: the arrow keys move within
 * the line and through what was entered earlier in the session. It needs
 * nothing but the terminal interface and a handful of escape sequences
 * every terminal emulator understands. When standard input is not a
 * terminal, lines are read plainly and none of this is used.
 *
 * Pasted text is taken whole. The editor asks the terminal to mark a paste
 * (bracketed paste), reads all of it at once, and then enters it line by
 * line as if it had been typed, except that nothing in it acts as an
 * editing key. A terminal that does not mark pastes sends them as typing,
 * which works too, a line at a time.
 */
static struct {
    struct termios saved;
    int raw, registered;
    char **lines; /* history, oldest first */
    int count, cap;
    char *paste;  /* pasted text still to be entered */
    size_t paste_len, paste_pos;
} ed;

static void out(const char *s, size_t n);

/*
 * Switching mode must not throw away what has been typed or pasted ahead,
 * and must not wait for anything either: it happens at once and leaves the
 * input alone. Waiting for output to drain would hold the terminal in line
 * mode until whoever is on the other side has read it, and on a
 * pseudo-terminal on BSD and macOS that can be long enough for the next
 * keys to arrive first and be edited by the terminal driver instead of by us.
 */
static void raw_off(void)
{
    if (ed.raw) {
        out("\x1b[?2004l", 8);
        tcsetattr(STDIN_FILENO, TCSANOW, &ed.saved);
        ed.raw = 0;
    }
}

static int raw_on(void)
{
    struct termios t;
    if (tcgetattr(STDIN_FILENO, &ed.saved) != 0)
        return 0;
    if (!ed.registered) {
        atexit(raw_off);
        ed.registered = 1;
    }
    t = ed.saved;
    t.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    t.c_cflag |= CS8;
    t.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &t) != 0)
        return 0;
    ed.raw = 1;
    out("\x1b[?2004h", 8);
    return 1;
}

static void out(const char *s, size_t n)
{
    while (n > 0) {
        ssize_t w = write(STDOUT_FILENO, s, n);
        if (w <= 0)
            return;
        s += w;
        n -= (size_t)w;
    }
}

static int columns(void)
{
#ifdef TIOCGWINSZ
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
        return ws.ws_col;
#endif
    return 80;
}

/* Text is UTF-8. A character starts at any byte that is not 10xxxxxx. */
static int is_cont(char ch) { return ((unsigned char)ch & 0xC0) == 0x80; }

static size_t step_left(const char *b, size_t pos)
{
    if (pos == 0)
        return 0;
    pos--;
    while (pos > 0 && is_cont(b[pos]))
        pos--;
    return pos;
}

static size_t step_right(const char *b, size_t len, size_t pos)
{
    if (pos >= len)
        return len;
    pos++;
    while (pos < len && is_cont(b[pos]))
        pos++;
    return pos;
}

static size_t count_chars(const char *b, size_t from, size_t to)
{
    size_t n = 0;
    for (size_t i = from; i < to; i++)
        if (!is_cont(b[i]))
            n++;
    return n;
}

/* Draw the line again with the cursor in place. A line wider than the
 * terminal is shown as a window that keeps the cursor in view. */
static void redraw(const char *prompt, const char *b, size_t len, size_t pos)
{
    size_t plen = strlen(prompt);
    size_t room = (size_t)columns();
    room = room > plen + 2 ? room - plen - 1 : 1;
    size_t start = 0;
    while (count_chars(b, start, pos) > room)
        start = step_right(b, len, start);
    size_t end = start, shown = 0;
    while (end < len && shown < room) {
        end = step_right(b, len, end);
        shown++;
    }
    char move[32];
    out("\r", 1);
    out(prompt, plen);
    out(b + start, end - start);
    out("\x1b[0K\r", 5);
    int n = snprintf(move, sizeof move, "\x1b[%dC",
                     (int)(plen + count_chars(b, start, pos)));
    out(move, (size_t)n);
}

static void history_add(const char *line)
{
    if (!line[0] ||
        (ed.count > 0 && strcmp(ed.lines[ed.count - 1], line) == 0))
        return;
    if (ed.count == ed.cap) {
        int cap = ed.cap ? ed.cap * 2 : 64;
        char **l = realloc(ed.lines, (size_t)cap * sizeof *l);
        if (!l)
            return;
        ed.lines = l;
        ed.cap = cap;
    }
    char *copy = malloc(strlen(line) + 1);
    if (!copy)
        return;
    strcpy(copy, line);
    ed.lines[ed.count++] = copy;
}

/*
 * Remember what was entered, as one line however many it took, so that it
 * comes back whole and can be edited and entered again. A line end becomes
 * a space, along with the indentation after it; inside a string it becomes
 * the escape for one, since there it is part of the value.
 */
static void history_add_source(const char *s, size_t n, size_t limit)
{
    char *flat = malloc(n * 2 + 1);
    size_t k = 0;
    char quote = 0;
    if (!flat)
        return;
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        n--;
    for (size_t i = 0; i < n; i++) {
        char ch = s[i];
        if (ch == '\n' && quote == '\'') {
            flat[k++] = '\\';
            flat[k++] = 'n';
        } else if (ch == '\n') {
            while (k > 0 && flat[k - 1] == ' ')
                k--;
            while (i + 1 < n && (s[i + 1] == ' ' || s[i + 1] == '\t' ||
                                 s[i + 1] == '\n'))
                i++;
            if (k > 0)
                flat[k++] = ' ';
        } else {
            if (quote == '\'' && ch == '\\' && i + 1 < n) {
                flat[k++] = ch;
                ch = s[++i];
            } else if (quote && ch == quote) {
                quote = 0;
            } else if (!quote && (ch == '\'' || ch == '"')) {
                quote = ch;
            }
            flat[k++] = ch;
        }
    }
    flat[k] = 0;
    if (k < limit)
        history_add(flat);
    free(flat);
}

static void history_free(void)
{
    for (int i = 0; i < ed.count; i++)
        free(ed.lines[i]);
    free(ed.lines);
    ed.lines = NULL;
    ed.count = ed.cap = 0;
}

static int read_byte(char *ch) { return read(STDIN_FILENO, ch, 1) == 1; }

static void paste_clear(void)
{
    free(ed.paste);
    ed.paste = NULL;
    ed.paste_len = ed.paste_pos = 0;
}

/* Is there pasted text that has not been entered yet? */
static int paste_pending(void) { return ed.paste_pos < ed.paste_len; }

/*
 * The terminal has said that a paste starts. Read it up to the mark that
 * ends it and keep it to be entered. Line ends become '\n' whatever the
 * terminal sent. Space at the end is dropped, but one line end is kept if
 * the paste had one, so that pasting whole lines enters the last of them
 * and pasting part of a line leaves it open for more typing.
 */
static void paste_read(void)
{
    static const char end[] = "\x1b[201~";
    size_t cap = 4096, n = 0;
    char *text = malloc(cap);
    char ch;
    if (!text)
        return;
    while (read_byte(&ch)) {
        if (n + 2 > cap) {
            char *bigger = realloc(text, cap * 2);
            if (!bigger)
                break;
            text = bigger;
            cap *= 2;
        }
        if (ch == '\n' && n > 0 && text[n - 1] == '\r')
            text[n - 1] = '\n';
        else
            text[n++] = ch;
        if (n >= 6 && memcmp(text + n - 6, end, 6) == 0) {
            n -= 6;
            break;
        }
    }
    int ended_line = 0;
    for (size_t i = 0; i < n; i++)
        if (text[i] == '\r')
            text[i] = '\n';
    while (n > 0 && (text[n - 1] == '\n' || text[n - 1] == ' ' ||
                     text[n - 1] == '\t')) {
        if (text[n - 1] == '\n')
            ended_line = 1;
        n--;
    }
    if (ended_line)
        text[n++] = '\n';
    paste_clear();
    ed.paste = text;
    ed.paste_len = n;
}

enum { LINE_OK, LINE_EOF, LINE_CANCEL };

/*
 * Read one line at a terminal into buf, without its newline.
 *
 *   left, right, Ctrl-B, Ctrl-F     move by one character
 *   Ctrl-left, Ctrl-right           move by one word
 *   Home, End, Ctrl-A, Ctrl-E       start and end of the line
 *   Backspace, Delete, Ctrl-D       remove a character
 *   Ctrl-W, Ctrl-K, Ctrl-U          remove a word, to the end, the whole line
 *   up, down, Ctrl-P, Ctrl-N        earlier and later lines of the session
 *   Ctrl-L                          clear the screen
 *   Ctrl-C                          abandon the input
 *   Ctrl-D on an empty line         end of input
 *
 * Pasted text waiting to be entered is taken before the keyboard: its
 * characters go in where the cursor is, and each line end in it ends a
 * line.
 */
static int edit_line(const char *prompt, char *buf, size_t cap)
{
    size_t len = 0, pos = 0;
    int at = ed.count;   /* history entry on show; ed.count is the new line */
    char *draft = NULL;  /* the new line, while an older one is on show */
    int result = LINE_OK;
    buf[0] = 0;
    fflush(stdout);
    if (!raw_on())
        return LINE_EOF;
    redraw(prompt, buf, len, pos);

    for (;;) {
        char ch;
        int key = 0; /* 'U' 'D' 'L' 'R' 'H' 'E' 'X' (delete) 'B' 'F' (word) */
        if (paste_pending()) {
            ch = ed.paste[ed.paste_pos++];
            if (ch == '\n')
                break;
            if (((unsigned char)ch >= 32 && ch != 127) || ch == '\t') {
                if (len + 1 < cap) {
                    memmove(buf + pos + 1, buf + pos, len - pos + 1);
                    buf[pos++] = ch == '\t' ? ' ' : ch;
                    len++;
                }
            }
            if (!paste_pending())
                redraw(prompt, buf, len, pos);
            continue;
        }
        if (!read_byte(&ch)) {
            result = LINE_EOF;
            break;
        }
        if (ch == '\r' || ch == '\n')
            break;
        if (ch == 27) {
            char a, b = 0;
            int p[2] = {0, 0}, np = 0;
            if (!read_byte(&a))
                continue;
            if (a == '[' || a == 'O') {
                /* A control sequence: numbers separated by ';', then one
                 * final byte that says which key it was. A control
                 * character has no place in one: the sequence was cut
                 * short, and waiting for its end would wait for ever. */
                while (read_byte(&b) && !(b >= 0x40 && b <= 0x7E)) {
                    if ((unsigned char)b < 32)
                        break;
                    if (b >= '0' && b <= '9' && np < 2)
                        p[np] = p[np] * 10 + (b - '0');
                    else if (b == ';')
                        np++;
                }
                if (b == '\r' || b == '\n')
                    break; /* Enter */
                if ((unsigned char)b < 32)
                    continue;
                int param = p[0], modifier = p[1];
                int word = modifier == 5 || modifier == 3;
                if (b == '~' && param == 200) {
                    paste_read();
                    continue;
                }
                switch (b) {
                case 'A': key = 'U'; break;
                case 'B': key = 'D'; break;
                case 'C': key = word ? 'F' : 'R'; break;
                case 'D': key = word ? 'B' : 'L'; break;
                case 'H': key = 'H'; break;
                case 'F': key = 'E'; break;
                case '~':
                    key = param == 1 || param == 7   ? 'H'
                          : param == 4 || param == 8 ? 'E'
                          : param == 3               ? 'X'
                                                     : 0;
                    break;
                default: break;
                }
            } else if (a == 'b') {
                key = 'B';
            } else if (a == 'f') {
                key = 'F';
            }
            if (!key)
                continue;
        } else {
            switch (ch) {
            case 1: key = 'H'; break;  /* Ctrl-A */
            case 2: key = 'L'; break;  /* Ctrl-B */
            case 5: key = 'E'; break;  /* Ctrl-E */
            case 6: key = 'R'; break;  /* Ctrl-F */
            case 14: key = 'D'; break; /* Ctrl-N */
            case 16: key = 'U'; break; /* Ctrl-P */
            default: break;
            }
        }

        if (key == 'U' || key == 'D') {
            int to = key == 'U' ? at - 1 : at + 1;
            if (to < 0 || to > ed.count)
                continue;
            if (at == ed.count) {
                free(draft);
                draft = malloc(len + 1);
                if (draft)
                    memcpy(draft, buf, len + 1);
            }
            const char *src = to == ed.count ? (draft ? draft : "") : ed.lines[to];
            len = strlen(src);
            if (len >= cap)
                len = cap - 1;
            memcpy(buf, src, len);
            buf[len] = 0;
            pos = len;
            at = to;
        } else if (key == 'L') {
            pos = step_left(buf, pos);
        } else if (key == 'R') {
            pos = step_right(buf, len, pos);
        } else if (key == 'B') {
            while (pos > 0 && buf[pos - 1] == ' ')
                pos--;
            while (pos > 0 && buf[pos - 1] != ' ')
                pos--;
        } else if (key == 'F') {
            while (pos < len && buf[pos] == ' ')
                pos++;
            while (pos < len && buf[pos] != ' ')
                pos++;
        } else if (key == 'H') {
            pos = 0;
        } else if (key == 'E') {
            pos = len;
        } else if (key == 'X' || (ch == 4 && len > 0)) {
            size_t next = step_right(buf, len, pos);
            memmove(buf + pos, buf + next, len - next + 1);
            len -= next - pos;
        } else if (ch == 4) { /* Ctrl-D on an empty line */
            result = LINE_EOF;
            break;
        } else if (ch == 3) { /* Ctrl-C */
            result = LINE_CANCEL;
            break;
        } else if (ch == 127 || ch == 8) {
            size_t prev = step_left(buf, pos);
            memmove(buf + prev, buf + pos, len - pos + 1);
            len -= pos - prev;
            pos = prev;
        } else if (ch == 23) { /* Ctrl-W */
            size_t from = pos;
            while (from > 0 && buf[from - 1] == ' ')
                from--;
            while (from > 0 && buf[from - 1] != ' ')
                from--;
            memmove(buf + from, buf + pos, len - pos + 1);
            len -= pos - from;
            pos = from;
        } else if (ch == 11) { /* Ctrl-K */
            len = pos;
            buf[len] = 0;
        } else if (ch == 21) { /* Ctrl-U */
            len = pos = 0;
            buf[0] = 0;
        } else if (ch == 12) { /* Ctrl-L */
            out("\x1b[H\x1b[2J", 7);
        } else if ((unsigned char)ch >= 32 || ch == '\t') {
            if (len + 1 >= cap)
                continue;
            memmove(buf + pos + 1, buf + pos, len - pos + 1);
            buf[pos++] = ch == '\t' ? ' ' : ch;
            len++;
        } else {
            continue;
        }
        redraw(prompt, buf, len, pos);
    }

    free(draft);
    if (result == LINE_OK)
        redraw(prompt, buf, len, len);
    raw_off();
    out(result == LINE_CANCEL ? "^C\n" : "\n", result == LINE_CANCEL ? 3 : 1);
    return result;
}

/* Is the input the word `exit` or `quit`, with nothing else but a period? */
static int is_exit(const char *s, size_t n)
{
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' ||
                     s[n - 1] == '\t' || s[n - 1] == '.'))
        n--;
    while (n > 0 && (*s == ' ' || *s == '\t')) {
        s++;
        n--;
    }
    return n == 4 && (memcmp(s, "exit", 4) == 0 || memcmp(s, "quit", 4) == 0);
}

static void repl(SkepVat *vat, int64_t fuel)
{
    enum { LINE_MAX_BYTES = 16384 };
    size_t cap = 8192, n = 0;
    char *buf = malloc(cap);
    char *line = malloc(LINE_MAX_BYTES);
    const char *term = getenv("TERM");
    int editing = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && term &&
                  strcmp(term, "dumb") != 0;
    if (!buf || !line) {
        free(buf);
        free(line);
        return;
    }
    printf("Skep 0.3 (M2). Type exit or press Ctrl-D to leave.\n");
    /* At the prompt a turn that fails is kept, to be looked at and taken
     * up again; the prompt shows how many are being kept. */
    if (ask_fd < 0) {
        skep_halt_on_error(vat, 1);
        hinting = 1;
    }
    for (;;) {
        char counted[32];
        int kept = ask_fd >= 0 ? 0 : skep_halted_count(vat);
        const char *prompt = n ? "  ... " : "skep> ";
        if (!n && kept) {
            snprintf(counted, sizeof counted, "skep[%d]> ", kept);
            prompt = counted;
        }
        if (editing) {
            int r = edit_line(prompt, line, LINE_MAX_BYTES - 1);
            if (r == LINE_EOF)
                break;
            if (r == LINE_CANCEL) {
                paste_clear();
                n = 0;
                continue;
            }
            strcat(line, "\n");
        } else {
            fputs(prompt, stdout);
            fflush(stdout);
            if (!fgets(line, LINE_MAX_BYTES, stdin)) {
                fputc('\n', stdout);
                break;
            }
        }
        size_t l = strlen(line);
        if (n == 0 && !paste_pending() && is_exit(line, l))
            break;
        if (n + l + 1 > cap) {
            cap = (n + l + 1) * 2;
            char *bigger = realloc(buf, cap);
            if (!bigger)
                break;
            buf = bigger;
        }
        memcpy(buf + n, line, l);
        n += l;
        /* Run when every bracket is closed. A paste is run as a whole, the
         * way a file would be, so its lines may break anywhere. */
        if (!is_complete(buf, n) || paste_pending())
            continue;
        if (editing)
            history_add_source(buf, n, LINE_MAX_BYTES - 1);
        if (ask_fd >= 0)
            ask("eval", buf, n);
        else
            run_source(vat, buf, n, fuel, 1, 1);
        n = 0;
    }
    paste_clear();
    history_free();
    free(buf);
    free(line);
}

static void usage(void)
{
    fprintf(stderr,
            "usage: skep [options] [file.skep]\n"
            "  -e CODE        run CODE and print each result\n"
            "  --fuel N       sends and loop turns per run slice (default 100000)\n"
            "  --threads N    run the vats on up to N threads (default 1, and\n"
            "                 then the order of turns is the same on every run)\n"
            "  --slice N      with --threads: fuel a thread runs a vat for before\n"
            "                 others may have it (default 20000; small for tests)\n"
            "  --heap BYTES   initial heap size (default 1048576)\n"
            "  --gc-stress    collect on every allocation\n"
            "  --keep-going   continue a file after a runtime error\n"
            "  --driver CMD   run CMD and attach it as the port `model`\n"
            "  --replay FILE  answer `model` and the clock from a recording\n"
"  --serve PATH   keep the image up and answer at PATH, a socket of this\n"
"                 machine's, until asked to stop (after a file or -e, if\n"
"                 one is given)\n"
"  --ask PATH     speak to the image served at PATH: with -e or a file,\n"
"                 have it run that; with neither, be a prompt for it;\n"
"                 with --stop, end it\n"
"  --save FILE    when done, write the whole image to FILE\n"
"  --load FILE    start from an image written with --save or `image save:`\n"
"  --journal FILE keep a journal of what enters the image in FILE; if it\n"
"                 holds one already, go on from where that ends\n"
"  --rerun FILE   apply a journal first, without adding to it\n"
"  --until N      with --rerun: stop after entry N\n"
"  --show-journal FILE  list a journal's entries\n"
"  --verify       check every method the compiler makes before it may run\n"
"  --no-verify    check no method (none is checked yet without --verify)\n"
"  --no-boot      compile the kernel at the start; do not use the boot image\n"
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
    int stats = 0, failed = 0, keep_going = 0;
    const char *file = NULL, *code = NULL;
    const char *driver = NULL, *replay = NULL, *record = NULL;
    const char *write_boot = NULL, *save = NULL, *load = NULL;
    const char *journal = NULL, *rerun = NULL;
    const char *serve_path = NULL, *ask_path = NULL;
    int ask_stop = 0;
    long until = 0;
    int no_boot = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--gc-stress")) {
            cfg.gc_stress = 1;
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
            if (cfg.threads > 64)
                cfg.threads = 64;
        } else if (!strcmp(argv[i], "--slice") && i + 1 < argc) {
            cfg.slice = strtoll(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--heap") && i + 1 < argc) {
            cfg.heap_bytes = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--keep-going")) {
            keep_going = 1;
        } else if (!strcmp(argv[i], "--driver") && i + 1 < argc) {
            driver = argv[++i];
        } else if (!strcmp(argv[i], "--write-boot") && i + 1 < argc) {
            write_boot = argv[++i];
        } else if (!strcmp(argv[i], "--no-boot")) {
            no_boot = 1;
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
        } else if (argv[i][0] == '-') {
            usage();
            return 2;
        } else {
            file = argv[i];
        }
    }

    if (ask_path) {
        /* The other end of --serve: no image here, only a way to one. */
        ask_fd = ask_open(ask_path);
        if (ask_fd < 0) {
            fprintf(stderr, "skep: no image is served at %s\n", ask_path);
            return 1;
        }
        if (ask_stop) {
            failed = ask("stop", "", 0);
        } else if (code) {
            failed = ask("eval", code, strlen(code));
        } else if (file) {
            size_t len;
            char *src = read_file(file, &len);
            if (!src) {
                fprintf(stderr, "skep: cannot read %s\n", file);
                return 1;
            }
            failed = ask("eval", src, len);
            free(src);
        } else {
            repl(NULL, 0);
        }
        close(ask_fd);
        return failed;
    }

    if (cfg.threads > 1 && (journal || rerun)) {
        fprintf(stderr, "skep: a journal is kept and put in again on one "
                        "thread; --threads cannot be used with it yet\n");
        return 2;
    }
    if (cfg.threads > 1) {
        cfg.host.lock = host_lock;
        cfg.host.unlock = host_unlock;
        cfg.host.wait = host_wait;
        cfg.host.wake = host_wake;
        cfg.host.helpers = host_helpers;
        cfg.host.rest = host_rest;
        pool.wanted = cfg.threads - 1;
        run_threads = cfg.threads;
        atexit(pool_end);
    }

    /* The built-in objects come ready made inside the program, as the
     * boot image the build wrote. Writing one starts from the source. */
    if (skep_boot_len && !no_boot && !write_boot) {
        cfg.boot = skep_boot;
        cfg.boot_len = skep_boot_len;
    }
    char err[1024];
    image = skep_image_new(&cfg, err, sizeof err);
    if (!image) {
        fprintf(stderr, "skep: cannot start: %s\n", err);
        return 1;
    }
    if (write_boot) {
        void *bytes;
        size_t n = skep_boot_image(image, &bytes);
        FILE *out = fopen(write_boot, "wb");
        int ok = out && fwrite(bytes, 1, n, out) == n;
        if (out && fclose(out) != 0)
            ok = 0;
        free(bytes);
        skep_image_free(image);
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
            !skep_image_restore(image, bytes, n, &asker_id, err, sizeof err)) {
            fprintf(stderr, "skep: cannot load %s: %s\n", load,
                    in && bytes ? err : "the file could not be read");
            free(bytes);
            skep_image_free(image);
            return 1;
        }
        free(bytes);
    }
    /* A journal is applied before anything else enters the image: one
     * that is only rerun, or the one that is being kept, if it has
     * entries from a run before this one. */
    long replayed = -1;
    const char *first = rerun ? rerun : journal;
    if (first) {
        size_t n = 0, whole = 0;
        char *bytes = read_file(first, &n);
        if (!bytes && rerun) {
            fprintf(stderr, "skep: cannot read %s\n", rerun);
            skep_image_free(image);
            return 1;
        }
        if (bytes && n > 0) {
            replayed = skep_journal_replay(image, bytes, n, rerun ? until : 0,
                                           &whole, err, sizeof err);
            fflush(stdout);
            if (replayed < 0) {
                fprintf(stderr, "skep: cannot rerun %s: %s\n", first, err);
                free(bytes);
                skep_image_free(image);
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
        if (!journal_out || !skep_journal_begin(image)) {
            fprintf(stderr, "skep: cannot keep a journal in %s\n", journal);
            return 1;
        }
    }
    SkepVat *vat = skep_image_main(image);

    if (replay && !(model.replay = fopen(replay, "r"))) {
        fprintf(stderr, "skep: cannot read %s\n", replay);
        return 1;
    }
    if (record && !(model.record = fopen(record, "w"))) {
        fprintf(stderr, "skep: cannot write %s\n", record);
        return 1;
    }
    if (driver && !replay && start_driver(driver) != 0) {
        fprintf(stderr, "skep: cannot start the driver\n");
        return 1;
    }
    /* An image read from a file has its ports already, under the numbers
     * they had. A new one is given them, and the objects that ask them. */
    if (driver || replay) {
        model.port = skep_port_find(vat, "model");
        if (!model.port)
            model.port = skep_port_add(vat, "model");
    }
    clock_port = skep_port_find(vat, "clockPort");
    image_port = skep_port_find(vat, "imagePort");
    if (!clock_port) {
        static const char wrap[] = "clock := traits clock on: clockPort.";
        size_t pos = 0;
        clock_port = skep_port_add(vat, "clockPort");
        if (skep_compile_next(vat, wrap, sizeof wrap - 1, &pos) > 0)
            run_to_end(vat, fuel, 1);
    }
    if (!image_port) {
        static const char wrap[] = "image := traits image on: imagePort.";
        size_t pos = 0;
        image_port = skep_port_add(vat, "imagePort");
        if (skep_compile_next(vat, wrap, sizeof wrap - 1, &pos) > 0)
            run_to_end(vat, fuel, 1);
    }
    process_port = skep_port_find(vat, "processPort");
    if (!process_port) {
        static const char wrap[] =
            "processes := traits processes on: processPort.";
        size_t pos = 0;
        process_port = skep_port_add(vat, "processPort");
        if (skep_compile_next(vat, wrap, sizeof wrap - 1, &pos) > 0)
            run_to_end(vat, fuel, 1);
    }
    console_port = skep_port_find(vat, "consolePort");
    if (!console_port) {
        static const char wrap[] =
            "console := traits console on: consolePort.";
        size_t pos = 0;
        console_port = skep_port_add(vat, "consolePort");
        if (skep_compile_next(vat, wrap, sizeof wrap - 1, &pos) > 0)
            run_to_end(vat, fuel, 1);
    }
    /* Writing to a socket whose other end has gone is an error for the
     * Skep code that wrote, not the end of this program. */
    signal(SIGPIPE, SIG_IGN);
    socket_port = skep_port_find(vat, "socketPort");
    if (!socket_port) {
        static const char wrap[] =
            "sockets := traits sockets on: socketPort.";
        size_t pos = 0;
        socket_port = skep_port_add(vat, "socketPort");
        if (skep_compile_next(vat, wrap, sizeof wrap - 1, &pos) > 0)
            run_to_end(vat, fuel, 1);
    }
    if (load && replayed < 0) {
        /* The turn that asked for the image to be saved is told that it
         * is now going on from the file. With a journal it is not: the
         * journal holds what it was told the first time. */
        SkepVat *asker =
            asker_id == NO_ASKER ? NULL : skep_image_vat(image, (int)asker_id);
        int port;
        const char *text;
        size_t len;
        if (asker && skep_request(asker, &port, &text, &len) &&
            port == image_port)
            skep_reply(asker, "resumed", 7);
    }
    /* Whatever was under way when the image was saved, or when the
     * journal ends, is brought to its end. */
    if ((load || replayed >= 0) && run_to_end(vat, fuel, 0) == SKEP_ERROR)
        failed = 1;

    if (code) {
        failed = run_source(vat, code, strlen(code), fuel, 1, 1);
    } else if (file) {
        size_t len;
        char *src = read_file(file, &len);
        if (!src) {
            fprintf(stderr, "skep: cannot read %s\n", file);
            skep_image_free(image);
            return 1;
        }
        failed = run_source(vat, src, len, fuel, 0, !keep_going);
        free(src);
    } else if (!serve_path) {
        repl(vat, fuel);
    }
    if (serve_path && serve_at(vat, serve_path, fuel))
        failed = 1;
    /* A program that left vats waiting for sockets goes on for as long
     * as they wait: a server is such a program. (After a prompt or a
     * served image, leaving is leaving.) */
    while ((code || file) && !serve_path && parked_count > 0) {
        if (poll(parked, (nfds_t)parked_count, -1) < 0)
            continue;
        run_to_end(vat, fuel, 0);
    }

    if (stats) {
        SkepStats st;
        skep_image_stats(image, &st);
        fflush(stdout);
        fprintf(stderr, "started %s\n",
                skep_image_booted(image) ? "from the boot image"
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
        const char *problem = save_image(save, NO_ASKER);
        if (problem) {
            fprintf(stderr, "skep: cannot save %s: %s\n", save, problem);
            failed = 1;
        }
    }
    skep_image_free(image);
    if (journal_out)
        fclose(journal_out);
    stop_driver();
    return failed;
}

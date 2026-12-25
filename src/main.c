/*
 * main.c - the command-line host: a REPL and a file runner.
 *
 * This file is the only place that talks to the operating system. It drives
 * the vat in slices of fuel, which is how a scheduler will interleave many
 * vats from M2 onward.
 *
 * It is also the only file that needs more than C99: starting a driver
 * process uses POSIX pipes. A host without processes can leave that out and
 * still answer ports from a recording or from its own code.
 */
#define _POSIX_C_SOURCE 200809L

#include "skep.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static void host_write(void *ud, const char *buf, size_t len)
{
    (void)ud;
    fwrite(buf, 1, len, stdout);
}

static void report(SkepVat *vat)
{
    fflush(stdout);
    fprintf(stderr, "error: %s\n%s", skep_error(vat), skep_trace(vat));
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

/* Answer the request a waiting vat has made. */
static void serve(SkepVat *vat)
{
    int port, is_error = 0;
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
    if (port != model.port) {
        problem = "nothing is attached to this port";
    } else if (model.replay) {
        body = read_frame(model.replay, &is_error, &blen);
        if (!body)
            problem = "the recording has no reply left for this request";
    } else {
        write_frame(model.to, "ask", text, len);
        body = read_frame(model.from, &is_error, &blen);
        if (!body)
            problem = "the driver stopped answering";
    }
    if (problem) {
        skep_reply_error(vat, problem);
        return;
    }
    if (model.record)
        write_frame(model.record, is_error ? "error" : "reply", body, blen);
    if (is_error)
        skep_reply_error(vat, body);
    else
        skep_reply(vat, body, blen);
    free(body);
}

static SkepStatus run_to_end(SkepVat *vat, int64_t fuel)
{
    SkepStatus st;
    for (;;) {
        st = skep_run(vat, fuel);
        if (st == SKEP_WAIT)
            serve(vat);
        else if (st != SKEP_YIELD)
            return st;
    }
}

/* Run every statement in src. Returns 0 if all of them succeeded. */
static int run_source(SkepVat *vat, const char *src, size_t len, int64_t fuel,
                      int echo, int stop_on_error)
{
    size_t pos = 0;
    int failed = 0;
    for (;;) {
        int r = skep_compile_next(vat, src, len, &pos);
        if (r == 0)
            break;
        if (r < 0 || run_to_end(vat, fuel) == SKEP_ERROR) {
            report(vat);
            failed = 1;
            if (r < 0 || stop_on_error)
                break;
            continue;
        }
        if (!echo)
            continue;
        SkepStatus st = skep_begin_print(vat);
        if (st == SKEP_YIELD)
            st = run_to_end(vat, fuel);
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

static void repl(SkepVat *vat, int64_t fuel)
{
    char line[4096];
    size_t cap = 8192, n = 0;
    char *buf = malloc(cap);
    if (!buf)
        return;
    printf("Skep 0.2 (M1). End input with Ctrl-D.\n");
    for (;;) {
        fputs(n ? "  ... " : "skep> ", stdout);
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin))
            break;
        size_t l = strlen(line);
        if (n + l + 1 > cap) {
            cap = (n + l + 1) * 2;
            buf = realloc(buf, cap);
            if (!buf)
                return;
        }
        memcpy(buf + n, line, l);
        n += l;
        if (!is_complete(buf, n))
            continue;
        run_source(vat, buf, n, fuel, 1, 1);
        n = 0;
    }
    fputc('\n', stdout);
    free(buf);
}

static void usage(void)
{
    fprintf(stderr,
            "usage: skep [options] [file.skep]\n"
            "  -e CODE        run CODE and print each result\n"
            "  --fuel N       sends and loop turns per run slice (default 100000)\n"
            "  --heap BYTES   initial heap size (default 1048576)\n"
            "  --gc-stress    collect on every allocation\n"
            "  --keep-going   continue a file after a runtime error\n"
            "  --driver CMD   run CMD and attach it as the port `model`\n"
            "  --replay FILE  answer the port `model` from a recording\n"
            "  --record FILE  write each reply the port gets to FILE\n"
            "  --show-requests  print what is asked of the port\n"
            "  --stats        print VM statistics on exit\n");
}

int main(int argc, char **argv)
{
    SkepConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.host.write = host_write;
    int64_t fuel = 100000;
    int stats = 0, failed = 0, keep_going = 0;
    const char *file = NULL, *code = NULL;
    const char *driver = NULL, *replay = NULL, *record = NULL;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--gc-stress")) {
            cfg.gc_stress = 1;
        } else if (!strcmp(argv[i], "--stats")) {
            stats = 1;
        } else if (!strcmp(argv[i], "--fuel") && i + 1 < argc) {
            fuel = strtoll(argv[++i], NULL, 10);
            if (fuel < 1)
                fuel = 1;
        } else if (!strcmp(argv[i], "--heap") && i + 1 < argc) {
            cfg.heap_bytes = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--keep-going")) {
            keep_going = 1;
        } else if (!strcmp(argv[i], "--driver") && i + 1 < argc) {
            driver = argv[++i];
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

    char err[1024];
    SkepVat *vat = skep_vat_new(&cfg, err, sizeof err);
    if (!vat) {
        fprintf(stderr, "skep: cannot start: %s\n", err);
        return 1;
    }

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
    if (driver || replay)
        model.port = skep_port_add(vat, "model");

    if (code) {
        failed = run_source(vat, code, strlen(code), fuel, 1, 1);
    } else if (file) {
        size_t len;
        char *src = read_file(file, &len);
        if (!src) {
            fprintf(stderr, "skep: cannot read %s\n", file);
            skep_vat_free(vat);
            return 1;
        }
        failed = run_source(vat, src, len, fuel, 0, !keep_going);
        free(src);
    } else {
        repl(vat, fuel);
    }

    if (stats) {
        SkepStats st;
        skep_stats(vat, &st);
        fflush(stdout);
        fprintf(stderr,
                "collections %llu, sends %llu, cache hits %llu, "
                "bytecodes %llu, yields %llu, "
                "allocated %llu bytes, heap %lu of %lu bytes\n",
                (unsigned long long)st.gc_count,
                (unsigned long long)st.sends,
                (unsigned long long)st.cache_hits,
                (unsigned long long)st.instructions,
                (unsigned long long)st.yields,
                (unsigned long long)st.allocated_bytes,
                (unsigned long)st.heap_used, (unsigned long)st.heap_size);
    }
    skep_vat_free(vat);
    stop_driver();
    return failed;
}

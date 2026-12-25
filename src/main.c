/*
 * main.c - the command-line host: a REPL and a file runner.
 *
 * This file is the only place that talks to the operating system. It drives
 * the vat in slices of fuel, which is how a scheduler will interleave many
 * vats from M2 onward.
 */
#include "skep.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static SkepStatus run_to_end(SkepVat *vat, int64_t fuel)
{
    SkepStatus st;
    do
        st = skep_run(vat, fuel);
    while (st == SKEP_YIELD);
    return st;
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
            report(vat);
            failed = 1;
            continue;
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
    printf("Skep 0.1 (M0). End input with Ctrl-D.\n");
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
    return failed;
}

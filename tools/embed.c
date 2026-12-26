/*
 * embed.c - turn a text file into a C source file holding it as an array.
 *
 * Used at build time to put the kernel and the libraries inside the VM binary, so that a
 * vat can start with no file system at all.
 *
 *   embed <input> <output.c> <symbol>
 */
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: embed <input> <output.c> <symbol>\n");
        return 2;
    }
    FILE *in = fopen(argv[1], "rb");
    FILE *out = fopen(argv[2], "w");
    if (!in || !out) {
        fprintf(stderr, "embed: cannot open files\n");
        return 1;
    }
    fprintf(out, "/* Generated from %s. Do not edit. */\n", argv[1]);
    fprintf(out, "#include <stddef.h>\nconst char %s[] = {", argv[3]);
    int ch;
    unsigned long n = 0;
    while ((ch = fgetc(in)) != EOF) {
        if (n % 16 == 0)
            fprintf(out, "\n   ");
        fprintf(out, " %d,", ch > 127 ? ch - 256 : ch);
        n++;
    }
    fprintf(out, "\n    0};\nconst size_t %s_len = %lu;\n", argv[3], n);
    fclose(in);
    fclose(out);
    return 0;
}

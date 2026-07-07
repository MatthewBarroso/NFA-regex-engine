/* ren — match text against a regex compiled to an NFA. */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "regex.h"

static void usage(FILE *fp)
{
    fputs("usage: ren [-a] [-d] [-g] <pattern> [text ...]\n"
          "  -a  anchored: the whole text must match (default: substring search)\n"
          "  -d  dump the compiled NFA to stdout\n"
          "  -g  grep mode: read lines from stdin, print those that match\n"
          "With no text arguments and no -g, just compiles the pattern and\n"
          "reports its NFA size.\n"
          "exit status: 0 match found, 1 no match, 2 error\n", fp);
}

int main(int argc, char **argv)
{
    int anchored = 0, grep = 0, dump = 0, any = 0, i = 1;
    const char *pattern;
    char err[256];
    Regex *re;

    for (; i < argc && argv[i][0] == '-' && argv[i][1] != '\0'; i++) {
        if (strcmp(argv[i], "-a") == 0) {
            anchored = 1;
        } else if (strcmp(argv[i], "-g") == 0) {
            grep = 1;
        } else if (strcmp(argv[i], "-d") == 0) {
            dump = 1;
        } else if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        } else {
            usage(stderr);
            return 2;
        }
    }
    if (i >= argc) {
        usage(stderr);
        return 2;
    }
    pattern = argv[i++];

    re = re_compile(pattern, err, sizeof err);
    if (!re) {
        fprintf(stderr, "ren: bad pattern: %s\n", err);
        return 2;
    }
    if (dump)
        re_dump(re, stdout);

    if (grep) {
        char *line = NULL;
        size_t cap = 0;
        ssize_t len;

        while ((len = getline(&line, &cap, stdin)) != -1) {
            if (len > 0 && line[len - 1] == '\n')
                line[len - 1] = '\0';
            if (anchored ? re_match(re, line) : re_search(re, line)) {
                puts(line);
                any = 1;
            }
        }
        free(line);
    } else if (i >= argc) {
        printf("pattern OK: %d NFA states\n", re_state_count(re));
        any = 1;
    } else {
        for (; i < argc; i++) {
            int m = anchored ? re_match(re, argv[i]) : re_search(re, argv[i]);
            printf("%s: %s\n", argv[i], m ? "match" : "no match");
            any |= m;
        }
    }
    re_free(re);
    return any ? 0 : 1;
}

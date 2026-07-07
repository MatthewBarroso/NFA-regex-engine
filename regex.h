#ifndef REGEX_ENGINE_H
#define REGEX_ENGINE_H

#include <stddef.h>
#include <stdio.h>

typedef struct Regex Regex;

/* Compile a pattern into an NFA.  Returns NULL on error; if errbuf is
 * non-NULL, an error message is written into it. */
Regex *re_compile(const char *pattern, char *errbuf, size_t errlen);

/* Return 1 if the entire text matches the pattern, else 0. */
int re_match(Regex *re, const char *text);

/* Return 1 if any substring of text matches the pattern, else 0. */
int re_search(Regex *re, const char *text);

/* Number of NFA states in the compiled automaton. */
int re_state_count(const Regex *re);

/* Print a human-readable listing of the NFA. */
void re_dump(const Regex *re, FILE *fp);

void re_free(Regex *re);

#endif

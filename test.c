/* Tests and benchmarks for the NFA regex engine. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "regex.h"

static int nrun = 0, nfail = 0;

static void check(const char *pat, const char *text, int anchored, int want)
{
    char err[256];
    Regex *re = re_compile(pat, err, sizeof err);
    int got;

    nrun++;
    if (!re) {
        printf("FAIL: /%s/ did not compile: %s\n", pat, err);
        nfail++;
        return;
    }
    got = anchored ? re_match(re, text) : re_search(re, text);
    if (got != want) {
        printf("FAIL: /%s/ vs \"%s\" (%s): got %d, want %d\n",
               pat, text, anchored ? "match" : "search", got, want);
        nfail++;
    }
    re_free(re);
}

static void check_error(const char *pat)
{
    char err[256];
    Regex *re = re_compile(pat, err, sizeof err);

    nrun++;
    if (re) {
        printf("FAIL: /%s/ compiled but should be a syntax error\n", pat);
        nfail++;
        re_free(re);
    }
}

/* (a?){N}a{N} against "a"*N needs 2^N steps in a backtracking engine;
 * the lockstep NFA does it in O(N^2). */
static void pathological(void)
{
    enum { N = 30 };
    char pat[4 * N + 16], text[N + 1], err[256];
    char *w = pat;
    int i, ok;
    Regex *re;
    clock_t t0;
    double dt;

    for (i = 0; i < N; i++) {
        *w++ = 'a';
        *w++ = '?';
    }
    for (i = 0; i < N; i++)
        *w++ = 'a';
    *w = '\0';
    memset(text, 'a', N);
    text[N] = '\0';

    nrun++;
    re = re_compile(pat, err, sizeof err);
    if (!re) {
        printf("FAIL: pathological pattern did not compile: %s\n", err);
        nfail++;
        return;
    }
    t0 = clock();
    ok = re_match(re, text);
    dt = (double)(clock() - t0) / CLOCKS_PER_SEC;
    if (!ok || dt > 2.0) {
        printf("FAIL: pathological a?{%d}a{%d}: match=%d time=%.3fs\n",
               N, N, ok, dt);
        nfail++;
    } else {
        printf("pathological (a?){%d}a{%d}: matched in %.6fs "
               "(%d NFA states; a backtracker would need ~2^%d steps)\n",
               N, N, dt, re_state_count(re), N);
    }
    re_free(re);
}

/* Scan several MB of text once to show throughput. */
static void throughput(void)
{
    size_t n = (size_t)8 << 20;  /* 8 MiB */
    char *big = malloc(n + 1);
    const char *needle = "reach me at hello@example.com thanks";
    char err[256];
    Regex *re;
    clock_t t0;
    double dt;
    int ok;

    nrun++;
    if (!big) {
        printf("FAIL: throughput: out of memory\n");
        nfail++;
        return;
    }
    memset(big, ' ', n);
    memcpy(big + n - strlen(needle) - 1, needle, strlen(needle));
    big[n] = '\0';

    re = re_compile("\\w+@\\w+\\.\\w+", err, sizeof err);
    if (!re) {
        printf("FAIL: throughput pattern did not compile: %s\n", err);
        nfail++;
        free(big);
        return;
    }
    t0 = clock();
    ok = re_search(re, big);
    dt = (double)(clock() - t0) / CLOCKS_PER_SEC;
    if (!ok) {
        printf("FAIL: throughput: did not find the planted match\n");
        nfail++;
    } else {
        printf("throughput: scanned 8 MiB for /\\w+@\\w+\\.\\w+/ in %.3fs "
               "(%.1f MB/s)\n", dt, dt > 0 ? 8.0 / dt : 0.0);
    }
    re_free(re);
    free(big);
}

int main(void)
{
    /* literals and search vs whole-string match */
    check("abc", "abc", 1, 1);
    check("abc", "abx", 1, 0);
    check("abc", "xxabcxx", 0, 1);
    check("abc", "xxabcxx", 1, 0);
    check("b", "abc", 0, 1);
    check("b", "abc", 1, 0);
    check("", "", 1, 1);
    check("", "x", 1, 0);
    check("", "x", 0, 1);

    /* dot */
    check("a.c", "abc", 1, 1);
    check("a.c", "a\nc", 1, 0);   /* . does not match newline */
    check(".", "\n", 1, 0);
    check("a..d", "abcd", 1, 1);

    /* quantifiers */
    check("ab*c", "ac", 1, 1);
    check("ab*c", "abbbc", 1, 1);
    check("ab+c", "ac", 1, 0);
    check("ab+c", "abc", 1, 1);
    check("ab?c", "abc", 1, 1);
    check("ab?c", "ac", 1, 1);
    check("ab?c", "abbc", 1, 0);
    check("a**", "aaa", 1, 1);    /* redundant star is harmless */

    /* alternation and grouping */
    check("cat|dog", "dog", 1, 1);
    check("cat|dog", "cow", 1, 0);
    check("a(b|c)d", "acd", 1, 1);
    check("a(b|c)d", "aed", 1, 0);
    check("a(b|)c", "ac", 1, 1);
    check("a|", "", 1, 1);
    check("(ab)+", "ababab", 1, 1);
    check("(ab)+", "abab ab", 1, 0);
    check("((a|b)c)+", "acbc", 1, 1);
    check("(a|b)*c", "ababc", 1, 1);
    check("(a*)*", "aaa", 1, 1);  /* epsilon cycle must not hang */
    check("(a+)+b", "aaab", 1, 1);

    /* character classes */
    check("[a-c]+", "abcb", 1, 1);
    check("[a-c]+", "abd", 1, 0);
    check("[^a-c]+", "xyz", 1, 1);
    check("[^a-c]", "b", 0, 0);
    check("[^x]", "\n", 1, 1);    /* negated class does match newline */
    check("[]a]", "]", 1, 1);     /* leading ] is a literal */
    check("[-a]", "-", 1, 1);
    check("[a-]", "-", 1, 1);
    check("[A-Za-z]+", "Hello", 1, 1);
    check("[\\d,]+", "1,2,3", 1, 1);

    /* escapes */
    check("\\d+", "123", 1, 1);
    check("\\d+", "12a", 1, 0);
    check("\\D", "5", 1, 0);
    check("\\w+", "ab_1", 1, 1);
    check("\\W", "_", 1, 0);
    check("\\s", "\t", 1, 1);
    check("\\S", " ", 1, 0);
    check("\\.", ".", 1, 1);
    check("\\.", "a", 1, 0);
    check("\\x41+", "AAA", 1, 1);
    check("\\x0a", "\n", 1, 1);
    check("a\\tb", "a\tb", 1, 1);

    /* anchors */
    check("^abc", "abcd", 0, 1);
    check("^bcd", "abcd", 0, 0);
    check("bcd$", "abcd", 0, 1);
    check("bc$", "abcd", 0, 0);
    check("^abcd$", "abcd", 0, 1);
    check("^$", "", 0, 1);
    check("^$", "x", 0, 0);
    check("a$", "abc", 0, 0);

    /* word boundaries */
    check("\\bcat\\b", "the cat sat", 0, 1);
    check("\\bcat\\b", "concat sat", 0, 0);
    check("\\bcat\\b", "catalog", 0, 0);
    check("cat\\B", "catalog", 0, 1);
    check("cat\\B", "cat log", 0, 0);
    check("[\\b]", "\b", 1, 1);   /* inside a class, \b is backspace */

    /* counted repetition */
    check("a{3}", "aaa", 1, 1);
    check("a{3}", "aa", 1, 0);
    check("a{3}", "aaaa", 1, 0);
    check("a{2,}", "aaaa", 1, 1);
    check("a{2,}", "a", 1, 0);
    check("x{2,4}", "x", 1, 0);
    check("x{2,4}", "xx", 1, 1);
    check("x{2,4}", "xxxx", 1, 1);
    check("x{2,4}", "xxxxx", 1, 0);
    check("a{0,2}", "", 1, 1);
    check("a{0,0}b", "b", 1, 1);
    check("(ab){2}", "abab", 1, 1);
    check("a{x}", "a{x}", 1, 1);  /* invalid quantifier is a literal */

    /* syntax errors */
    check_error("(");
    check_error("a)");
    check_error(")");
    check_error("[a");
    check_error("a{2,1}");
    check_error("*");
    check_error("+a");
    check_error("\\");
    check_error("\\1");
    check_error("a{1001}");
    check_error("\\x");
    check_error("[z-a]");
    check_error("(?:a)");         /* PCRE extensions are not supported */

    pathological();
    throughput();

    printf("%d/%d tests passed\n", nrun - nfail, nrun);
    return nfail ? 1 : 0;
}

/*
 * regex.c — a regular-expression engine that compiles patterns to a
 * nondeterministic finite automaton (Thompson's construction) and runs
 * the NFA over the input in lockstep, advancing every live state one
 * character at a time.
 *
 * Because the simulation never backtracks, matching costs at most
 * O(states x text) — pathological patterns such as (a?){30}a{30} that
 * take exponential time in backtracking engines run in linear time here.
 *
 * Pipeline: parse (recursive descent, builds an AST)
 *         -> compile (Thompson construction, AST -> NFA fragments)
 *         -> simulate (lockstep over the text with epsilon closures).
 */

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "regex.h"

#define MAXSTATES 50000  /* cap on NFA size; bounds {m,n} expansion */
#define MAXREPEAT 1000   /* largest count allowed in {m,n} */

static void setbit(unsigned char set[32], int c)
{
    set[c >> 3] |= (unsigned char)(1 << (c & 7));
}

static int testbit(const unsigned char set[32], int c)
{
    return set[c >> 3] & (1 << (c & 7));
}

/* ---------------------------------------------------------------------
 * AST
 * ------------------------------------------------------------------- */

typedef enum {
    N_CHAR, N_ANY, N_CLASS, N_CAT, N_ALT, N_REP,
    N_BOL, N_EOL, N_WB, N_NWB, N_EMPTY
} NodeType;

typedef struct Node Node;
struct Node {
    NodeType type;
    unsigned char c;        /* N_CHAR */
    unsigned char set[32];  /* N_CLASS: 256-bit membership bitmap */
    int min, max;           /* N_REP; max == -1 means unbounded */
    Node *l, *r;
};

static void node_free(Node *n)
{
    if (!n)
        return;
    node_free(n->l);
    node_free(n->r);
    free(n);
}

/* ---------------------------------------------------------------------
 * Parser
 * ------------------------------------------------------------------- */

typedef struct {
    const char *pat;  /* start of pattern, for error offsets */
    const char *p;    /* cursor */
    char *errbuf;
    size_t errlen;
    int failed;
} Parser;

static void perr(Parser *ps, const char *fmt, ...)
{
    va_list ap;
    size_t n;

    if (ps->failed)
        return;
    ps->failed = 1;
    if (!ps->errbuf || !ps->errlen)
        return;
    va_start(ap, fmt);
    vsnprintf(ps->errbuf, ps->errlen, fmt, ap);
    va_end(ap);
    n = strlen(ps->errbuf);
    if (n < ps->errlen)
        snprintf(ps->errbuf + n, ps->errlen - n, " (at offset %d)",
                 (int)(ps->p - ps->pat));
}

static Node *newnode(Parser *ps, NodeType type)
{
    Node *n = calloc(1, sizeof *n);

    if (!n)
        perr(ps, "out of memory");
    else
        n->type = type;
    return n;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Fill `set` (which must be zeroed) for \d \D \w \W \s \S.
 * Returns 1 if c named one of those classes. */
static int metaclass(int c, unsigned char set[32])
{
    int i, neg = 0;

    switch (c) {
    case 'D': neg = 1; /* fall through */
    case 'd':
        for (i = '0'; i <= '9'; i++) setbit(set, i);
        break;
    case 'W': neg = 1; /* fall through */
    case 'w':
        for (i = '0'; i <= '9'; i++) setbit(set, i);
        for (i = 'A'; i <= 'Z'; i++) setbit(set, i);
        for (i = 'a'; i <= 'z'; i++) setbit(set, i);
        setbit(set, '_');
        break;
    case 'S': neg = 1; /* fall through */
    case 's':
        setbit(set, ' ');  setbit(set, '\t'); setbit(set, '\n');
        setbit(set, '\r'); setbit(set, '\f'); setbit(set, '\v');
        break;
    default:
        return 0;
    }
    if (neg) {
        for (i = 0; i < 32; i++)
            set[i] = (unsigned char)~set[i];
        set[0] &= (unsigned char)~1;  /* never match NUL */
    }
    return 1;
}

/* Parse the character after a backslash (ps->p points at it).
 * Returns 2 for an assertion (\b/\B outside a class; *out is 'b' or 'B'),
 *         1 for a class escape (`set`, zeroed by the caller, is filled),
 *         0 for a single character (in *out),
 *        -1 on error. */
static int parse_escape(Parser *ps, int in_class, unsigned char set[32],
                        unsigned char *out)
{
    int c = (unsigned char)*ps->p;

    if (c == '\0') {
        perr(ps, "trailing backslash");
        return -1;
    }
    ps->p++;
    if (metaclass(c, set))
        return 1;
    switch (c) {
    case 'n': *out = '\n'; return 0;
    case 't': *out = '\t'; return 0;
    case 'r': *out = '\r'; return 0;
    case 'f': *out = '\f'; return 0;
    case 'v': *out = '\v'; return 0;
    case 'a': *out = '\a'; return 0;
    case 'e': *out = 0x1b; return 0;
    case '0': *out = '\0'; return 0;
    case 'b':
        if (in_class) { *out = '\b'; return 0; }
        *out = 'b';
        return 2;
    case 'B':
        if (in_class) {
            perr(ps, "\\B is not valid inside a character class");
            return -1;
        }
        *out = 'B';
        return 2;
    case 'x': {
        int hi = hexval((unsigned char)*ps->p), lo;
        if (hi < 0) {
            perr(ps, "expected hex digits after \\x");
            return -1;
        }
        ps->p++;
        lo = hexval((unsigned char)*ps->p);
        if (lo >= 0) {
            ps->p++;
            *out = (unsigned char)(hi * 16 + lo);
        } else {
            *out = (unsigned char)hi;
        }
        return 0;
    }
    case '1': case '2': case '3': case '4': case '5':
    case '6': case '7': case '8': case '9':
        perr(ps, "backreferences are not supported (a finite automaton cannot express them)");
        return -1;
    default:
        *out = (unsigned char)c;
        return 0;
    }
}

/* ps->p is just past '['. */
static Node *parse_class(Parser *ps)
{
    Node *n = newnode(ps, N_CLASS);
    int neg = 0, first = 1, i;

    if (!n)
        return NULL;
    if (*ps->p == '^') {
        neg = 1;
        ps->p++;
    }
    /* `first` lets a leading ']' be a literal, as in []abc] */
    while (first || *ps->p != ']') {
        unsigned char lo, hi;

        if (*ps->p == '\0') {
            perr(ps, "unterminated character class");
            node_free(n);
            return NULL;
        }
        first = 0;
        if (*ps->p == '\\') {
            unsigned char tmp[32] = {0};
            int k;
            ps->p++;
            k = parse_escape(ps, 1, tmp, &lo);
            if (k < 0) {
                node_free(n);
                return NULL;
            }
            if (k == 1) {  /* \d etc.: OR into the set, no range allowed */
                for (i = 0; i < 32; i++)
                    n->set[i] |= tmp[i];
                continue;
            }
        } else {
            lo = (unsigned char)*ps->p++;
        }
        if (*ps->p == '-' && ps->p[1] != ']' && ps->p[1] != '\0') {
            ps->p++;
            if (*ps->p == '\\') {
                unsigned char tmp[32] = {0};
                int k;
                ps->p++;
                k = parse_escape(ps, 1, tmp, &hi);
                if (k < 0) {
                    node_free(n);
                    return NULL;
                }
                if (k != 0) {
                    perr(ps, "a class escape cannot end a range");
                    node_free(n);
                    return NULL;
                }
            } else {
                hi = (unsigned char)*ps->p++;
            }
            if (hi < lo) {
                perr(ps, "invalid character range");
                node_free(n);
                return NULL;
            }
            for (i = lo; i <= hi; i++)
                setbit(n->set, i);
        } else {
            setbit(n->set, lo);
        }
    }
    ps->p++;  /* ']' */
    if (neg) {
        for (i = 0; i < 32; i++)
            n->set[i] = (unsigned char)~n->set[i];
        n->set[0] &= (unsigned char)~1;  /* never match NUL */
    }
    return n;
}

static Node *parse_alt(Parser *ps);

static Node *parse_atom(Parser *ps)
{
    Node *n;
    int c = (unsigned char)*ps->p;

    switch (c) {
    case '(':
        ps->p++;
        n = parse_alt(ps);
        if (ps->failed)
            return n;
        if (*ps->p != ')') {
            perr(ps, "missing closing parenthesis");
            return n;
        }
        ps->p++;
        return n;
    case '[':
        ps->p++;
        return parse_class(ps);
    case '.':
        ps->p++;
        return newnode(ps, N_ANY);
    case '^':
        ps->p++;
        return newnode(ps, N_BOL);
    case '$':
        ps->p++;
        return newnode(ps, N_EOL);
    case '*': case '+': case '?':
        perr(ps, "quantifier has nothing to repeat");
        return NULL;
    case '\\': {
        unsigned char set[32] = {0}, ch;
        int k;
        ps->p++;
        k = parse_escape(ps, 0, set, &ch);
        if (k < 0)
            return NULL;
        if (k == 2)
            return newnode(ps, ch == 'b' ? N_WB : N_NWB);
        if (k == 1) {
            n = newnode(ps, N_CLASS);
            if (n)
                memcpy(n->set, set, 32);
            return n;
        }
        n = newnode(ps, N_CHAR);
        if (n)
            n->c = ch;
        return n;
    }
    default:  /* includes literal '{', '}', ']' */
        ps->p++;
        n = newnode(ps, N_CHAR);
        if (n)
            n->c = (unsigned char)c;
        return n;
    }
}

/* At '{': parse {m}, {m,} or {m,n}.  Returns 1 and consumes it if valid;
 * returns 0 with ps->p restored if it is not a quantifier (so '{' falls
 * through as a literal), or 0 with ps->failed set on a real error. */
static int parse_count(Parser *ps, int *min, int *max)
{
    const char *save = ps->p;
    char *end;
    long m, n;

    ps->p++;
    if (!isdigit((unsigned char)*ps->p))
        goto literal;
    m = strtol(ps->p, &end, 10);
    ps->p = end;
    if (m > MAXREPEAT) {
        perr(ps, "repeat count too large (max %d)", MAXREPEAT);
        return 0;
    }
    if (*ps->p == '}') {
        ps->p++;
        *min = *max = (int)m;
        return 1;
    }
    if (*ps->p != ',')
        goto literal;
    ps->p++;
    if (*ps->p == '}') {
        ps->p++;
        *min = (int)m;
        *max = -1;
        return 1;
    }
    if (!isdigit((unsigned char)*ps->p))
        goto literal;
    n = strtol(ps->p, &end, 10);
    ps->p = end;
    if (*ps->p != '}')
        goto literal;
    ps->p++;
    if (n > MAXREPEAT) {
        perr(ps, "repeat count too large (max %d)", MAXREPEAT);
        return 0;
    }
    if (n < m) {
        perr(ps, "invalid repeat range: max is smaller than min");
        return 0;
    }
    *min = (int)m;
    *max = (int)n;
    return 1;

literal:
    ps->p = save;
    return 0;
}

static Node *parse_rep(Parser *ps)
{
    Node *n = parse_atom(ps);

    while (n && !ps->failed) {
        Node *r;
        int min, max;

        switch (*ps->p) {
        case '*': min = 0; max = -1; ps->p++; break;
        case '+': min = 1; max = -1; ps->p++; break;
        case '?': min = 0; max =  1; ps->p++; break;
        case '{':
            if (parse_count(ps, &min, &max))
                break;
            return n;  /* literal '{' (next atom) or error */
        default:
            return n;
        }
        r = newnode(ps, N_REP);
        if (!r)
            return n;
        r->l = n;
        r->min = min;
        r->max = max;
        n = r;
    }
    return n;
}

static Node *parse_cat(Parser *ps)
{
    Node *l = NULL;

    while (!ps->failed && *ps->p != '\0' && *ps->p != '|' && *ps->p != ')') {
        Node *r = parse_rep(ps);

        if (!r)
            break;
        if (!l) {
            l = r;
        } else {
            Node *n = newnode(ps, N_CAT);
            if (!n) {
                node_free(r);
                break;
            }
            n->l = l;
            n->r = r;
            l = n;
        }
    }
    if (!l)
        l = newnode(ps, N_EMPTY);
    return l;
}

static Node *parse_alt(Parser *ps)
{
    Node *l = parse_cat(ps);

    while (!ps->failed && *ps->p == '|') {
        Node *n, *r;

        ps->p++;
        r = parse_cat(ps);
        n = newnode(ps, N_ALT);
        if (!n) {
            node_free(r);
            break;
        }
        n->l = l;
        n->r = r;
        l = n;
    }
    return l;
}

static Node *parse(Parser *ps)
{
    Node *n = parse_alt(ps);

    if (!ps->failed && *ps->p != '\0')
        perr(ps, "unmatched closing parenthesis");
    return n;
}

/* ---------------------------------------------------------------------
 * NFA (Thompson construction)
 * ------------------------------------------------------------------- */

enum {
    S_CHAR, S_ANY, S_CLASS,          /* consume one character */
    S_SPLIT,                         /* epsilon; out and (optional) out1 */
    S_BOL, S_EOL, S_WB, S_NWB,       /* zero-width assertions */
    S_MATCH
};

typedef struct State State;
struct State {
    unsigned char type;
    unsigned char c;         /* S_CHAR */
    unsigned char set[32];   /* S_CLASS */
    State *out, *out1;
    int id;
    unsigned long gen;       /* last list generation this state joined */
};

struct Regex {
    State **states;
    int nstates, cap;
    State *start;
    State **lbuf1, **lbuf2;  /* scratch state lists for the simulation */
    unsigned long gen;
};

/* A fragment is a partly built NFA: a start state plus a list of
 * dangling out-pointers still to be connected.  The list is threaded
 * through the unset pointer fields themselves (Russ Cox's trick). */
typedef union Ptrlist Ptrlist;
union Ptrlist {
    Ptrlist *next;
    State *s;
};

typedef struct {
    State *start;
    Ptrlist *out;
} Frag;

typedef struct {
    Regex *re;
    char *errbuf;
    size_t errlen;
    int failed;
} Comp;

static void cerr(Comp *cp, const char *fmt, ...)
{
    va_list ap;

    if (cp->failed)
        return;
    cp->failed = 1;
    if (!cp->errbuf || !cp->errlen)
        return;
    va_start(ap, fmt);
    vsnprintf(cp->errbuf, cp->errlen, fmt, ap);
    va_end(ap);
}

static State *newstate(Comp *cp, int type)
{
    State *s;

    if (cp->failed)
        return NULL;
    if (cp->re->nstates >= MAXSTATES) {
        cerr(cp, "compiled NFA is too large (more than %d states)", MAXSTATES);
        return NULL;
    }
    if (cp->re->nstates == cp->re->cap) {
        int ncap = cp->re->cap ? cp->re->cap * 2 : 64;
        State **ns = realloc(cp->re->states, (size_t)ncap * sizeof *ns);
        if (!ns) {
            cerr(cp, "out of memory");
            return NULL;
        }
        cp->re->states = ns;
        cp->re->cap = ncap;
    }
    s = calloc(1, sizeof *s);
    if (!s) {
        cerr(cp, "out of memory");
        return NULL;
    }
    s->type = (unsigned char)type;
    s->id = cp->re->nstates;
    cp->re->states[cp->re->nstates++] = s;
    return s;
}

static Ptrlist *list1(State **outp)
{
    Ptrlist *l = (Ptrlist *)outp;

    l->next = NULL;
    return l;
}

static void patch(Ptrlist *l, State *s)
{
    Ptrlist *next;

    for (; l; l = next) {
        next = l->next;
        l->s = s;
    }
}

static Ptrlist *append(Ptrlist *l1, Ptrlist *l2)
{
    Ptrlist *head = l1;

    if (!l1)
        return l2;
    while (l1->next)
        l1 = l1->next;
    l1->next = l2;
    return head;
}

static Frag frag(State *start, Ptrlist *out)
{
    Frag f = {start, out};
    return f;
}

static Frag compile_node(Comp *cp, const Node *n);

/* A fragment matching the empty string: a lone epsilon state
 * (an S_SPLIT whose out1 stays NULL). */
static Frag empty_frag(Comp *cp)
{
    State *s = newstate(cp, S_SPLIT);

    if (!s)
        return frag(NULL, NULL);
    return frag(s, list1(&s->out));
}

static Frag cat2(Frag a, Frag b)
{
    patch(a.out, b.start);
    return frag(a.start, b.out);
}

static Frag quest_of(Comp *cp, Frag f)
{
    State *s = newstate(cp, S_SPLIT);

    if (!s)
        return frag(NULL, NULL);
    s->out = f.start;
    return frag(s, append(f.out, list1(&s->out1)));
}

/* Counted repetition compiles by expansion: e{m,n} becomes m copies of e
 * followed by n-m optional copies; e{m,} ends with e+ instead.  Each copy
 * is compiled fresh from the AST, and MAXSTATES bounds the blow-up. */
static Frag compile_rep(Comp *cp, const Node *n)
{
    Frag res = frag(NULL, NULL), f;
    State *s;
    int i, have = 0, plain;

    if (n->max == 0)
        return empty_frag(cp);

    if (n->max == -1 && n->min == 0) {  /* e* */
        f = compile_node(cp, n->l);
        s = newstate(cp, S_SPLIT);
        if (cp->failed || !s)
            return frag(NULL, NULL);
        s->out = f.start;
        patch(f.out, s);
        return frag(s, list1(&s->out1));
    }

    plain = (n->max == -1) ? n->min - 1 : n->min;
    for (i = 0; i < plain; i++) {
        f = compile_node(cp, n->l);
        if (cp->failed)
            return res;
        res = have ? cat2(res, f) : f;
        have = 1;
    }

    if (n->max == -1) {  /* trailing e+ */
        f = compile_node(cp, n->l);
        s = newstate(cp, S_SPLIT);
        if (cp->failed || !s)
            return res;
        patch(f.out, s);
        s->out = f.start;
        f = frag(f.start, list1(&s->out1));
        return have ? cat2(res, f) : f;
    }

    for (i = n->min; i < n->max; i++) {  /* optional copies */
        f = compile_node(cp, n->l);
        if (cp->failed)
            return res;
        f = quest_of(cp, f);
        if (cp->failed)
            return res;
        res = have ? cat2(res, f) : f;
        have = 1;
    }
    return have ? res : empty_frag(cp);
}

static Frag compile_node(Comp *cp, const Node *n)
{
    State *s;
    Frag a, b;

    if (cp->failed || !n)
        return frag(NULL, NULL);

    switch (n->type) {
    case N_CHAR:
        s = newstate(cp, S_CHAR);
        if (!s)
            return frag(NULL, NULL);
        s->c = n->c;
        return frag(s, list1(&s->out));
    case N_ANY:
        s = newstate(cp, S_ANY);
        if (!s)
            return frag(NULL, NULL);
        return frag(s, list1(&s->out));
    case N_CLASS:
        s = newstate(cp, S_CLASS);
        if (!s)
            return frag(NULL, NULL);
        memcpy(s->set, n->set, 32);
        return frag(s, list1(&s->out));
    case N_BOL:
    case N_EOL:
    case N_WB:
    case N_NWB:
        s = newstate(cp, n->type == N_BOL ? S_BOL :
                         n->type == N_EOL ? S_EOL :
                         n->type == N_WB  ? S_WB : S_NWB);
        if (!s)
            return frag(NULL, NULL);
        return frag(s, list1(&s->out));
    case N_EMPTY:
        return empty_frag(cp);
    case N_CAT:
        a = compile_node(cp, n->l);
        b = compile_node(cp, n->r);
        if (cp->failed)
            return frag(NULL, NULL);
        return cat2(a, b);
    case N_ALT:
        a = compile_node(cp, n->l);
        b = compile_node(cp, n->r);
        s = newstate(cp, S_SPLIT);
        if (cp->failed || !s)
            return frag(NULL, NULL);
        s->out = a.start;
        s->out1 = b.start;
        return frag(s, append(a.out, b.out));
    case N_REP:
        return compile_rep(cp, n);
    }
    return frag(NULL, NULL);
}

/* ---------------------------------------------------------------------
 * Simulation: run every live NFA state forward in lockstep.
 * ------------------------------------------------------------------- */

typedef struct {
    State **s;
    int n;
} List;

static int is_word(int c)
{
    return c == '_' || isalnum(c);
}

static int at_word_boundary(const char *pos, const char *begin)
{
    int prev = (pos == begin) ? '\0' : (unsigned char)pos[-1];
    int cur = (unsigned char)*pos;

    return is_word(prev) != is_word(cur);
}

/* Add s to list l, following epsilon edges and evaluating zero-width
 * assertions against the current position.  The generation stamp
 * deduplicates states, which also keeps epsilon cycles (e.g. (a*)*)
 * from looping.  Returns 1 if the match state was reached. */
static int addstate(List *l, State *s, const char *pos, const char *begin,
                    unsigned long gen)
{
    if (!s || s->gen == gen)
        return 0;
    s->gen = gen;
    switch (s->type) {
    case S_SPLIT:
        return addstate(l, s->out, pos, begin, gen)
             | addstate(l, s->out1, pos, begin, gen);
    case S_BOL:
        return pos == begin && addstate(l, s->out, pos, begin, gen);
    case S_EOL:
        return *pos == '\0' && addstate(l, s->out, pos, begin, gen);
    case S_WB:
        return at_word_boundary(pos, begin)
            && addstate(l, s->out, pos, begin, gen);
    case S_NWB:
        return !at_word_boundary(pos, begin)
            && addstate(l, s->out, pos, begin, gen);
    case S_MATCH:
        l->s[l->n++] = s;
        return 1;
    default:
        l->s[l->n++] = s;
        return 0;
    }
}

static int run(Regex *re, const char *text, int anchored)
{
    List clist, nlist, tmp;
    const char *p = text;
    unsigned long gen;
    int matched, i;

    clist.s = re->lbuf1;
    clist.n = 0;
    nlist.s = re->lbuf2;
    nlist.n = 0;

    gen = ++re->gen;
    matched = addstate(&clist, re->start, p, text, gen);

    for (;;) {
        /* Unanchored search: also start a fresh attempt here, which is
         * equivalent to prefixing the pattern with .*? */
        if (!anchored && !matched)
            matched = addstate(&clist, re->start, p, text, gen);
        if (matched && !anchored)
            return 1;
        if (*p == '\0')
            return matched;
        if (anchored && clist.n == 0)
            return 0;  /* every thread died */

        gen = ++re->gen;
        nlist.n = 0;
        matched = 0;
        for (i = 0; i < clist.n; i++) {
            State *s = clist.s[i];
            int c = (unsigned char)*p, ok;

            switch (s->type) {
            case S_CHAR:  ok = s->c == c;              break;
            case S_ANY:   ok = c != '\n';              break;
            case S_CLASS: ok = testbit(s->set, c) != 0; break;
            default:      ok = 0;                      break;  /* S_MATCH */
            }
            if (ok)
                matched |= addstate(&nlist, s->out, p + 1, text, gen);
        }
        tmp = clist;
        clist = nlist;
        nlist = tmp;
        p++;
    }
}

/* ---------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------- */

Regex *re_compile(const char *pattern, char *errbuf, size_t errlen)
{
    Parser ps;
    Comp cp;
    Node *ast;
    Regex *re;
    Frag f;
    State *m;

    if (errbuf && errlen)
        errbuf[0] = '\0';

    ps.pat = ps.p = pattern;
    ps.errbuf = errbuf;
    ps.errlen = errlen;
    ps.failed = 0;
    ast = parse(&ps);
    if (ps.failed) {
        node_free(ast);
        return NULL;
    }

    re = calloc(1, sizeof *re);
    if (!re) {
        node_free(ast);
        if (errbuf && errlen)
            snprintf(errbuf, errlen, "out of memory");
        return NULL;
    }

    cp.re = re;
    cp.errbuf = errbuf;
    cp.errlen = errlen;
    cp.failed = 0;
    f = compile_node(&cp, ast);
    m = newstate(&cp, S_MATCH);
    node_free(ast);
    if (cp.failed || !m) {
        re_free(re);
        return NULL;
    }
    patch(f.out, m);
    re->start = f.start;

    re->lbuf1 = malloc((size_t)re->nstates * sizeof *re->lbuf1);
    re->lbuf2 = malloc((size_t)re->nstates * sizeof *re->lbuf2);
    if (!re->lbuf1 || !re->lbuf2) {
        if (errbuf && errlen)
            snprintf(errbuf, errlen, "out of memory");
        re_free(re);
        return NULL;
    }
    return re;
}

int re_match(Regex *re, const char *text)
{
    return run(re, text, 1);
}

int re_search(Regex *re, const char *text)
{
    return run(re, text, 0);
}

int re_state_count(const Regex *re)
{
    return re->nstates;
}

void re_free(Regex *re)
{
    int i;

    if (!re)
        return;
    for (i = 0; i < re->nstates; i++)
        free(re->states[i]);
    free(re->states);
    free(re->lbuf1);
    free(re->lbuf2);
    free(re);
}

/* ---------------------------------------------------------------------
 * Debug dump
 * ------------------------------------------------------------------- */

static void dump_char(int c, FILE *fp)
{
    if (isprint(c))
        fputc(c, fp);
    else
        fprintf(fp, "\\x%02x", c);
}

static void dump_class(const unsigned char set[32], FILE *fp)
{
    int c = 0;

    fputc('[', fp);
    while (c < 256) {
        if (testbit(set, c)) {
            int d = c;
            while (d + 1 < 256 && testbit(set, d + 1))
                d++;
            dump_char(c, fp);
            if (d > c) {
                fputc('-', fp);
                dump_char(d, fp);
            }
            c = d + 1;
        } else {
            c++;
        }
    }
    fputc(']', fp);
}

void re_dump(const Regex *re, FILE *fp)
{
    int i;

    fprintf(fp, "start: s%d\n", re->start->id);
    for (i = 0; i < re->nstates; i++) {
        State *s = re->states[i];

        fprintf(fp, "s%-4d ", s->id);
        switch (s->type) {
        case S_CHAR:
            fprintf(fp, "char '");
            dump_char(s->c, fp);
            fprintf(fp, "' -> s%d\n", s->out->id);
            break;
        case S_ANY:
            fprintf(fp, "any . -> s%d\n", s->out->id);
            break;
        case S_CLASS:
            fprintf(fp, "class ");
            dump_class(s->set, fp);
            fprintf(fp, " -> s%d\n", s->out->id);
            break;
        case S_SPLIT:
            if (s->out1)
                fprintf(fp, "split -> s%d, s%d\n", s->out->id, s->out1->id);
            else
                fprintf(fp, "eps -> s%d\n", s->out->id);
            break;
        case S_BOL:
            fprintf(fp, "assert ^ -> s%d\n", s->out->id);
            break;
        case S_EOL:
            fprintf(fp, "assert $ -> s%d\n", s->out->id);
            break;
        case S_WB:
            fprintf(fp, "assert \\b -> s%d\n", s->out->id);
            break;
        case S_NWB:
            fprintf(fp, "assert \\B -> s%d\n", s->out->id);
            break;
        case S_MATCH:
            fprintf(fp, "match\n");
            break;
        }
    }
}

# ren — an NFA-based regex engine

A regular-expression engine in C99 (no dependencies) that compiles patterns
to a **nondeterministic finite automaton** using Thompson's construction and
runs the automaton over the input in **lockstep** — every live NFA state is
advanced one character at a time, so the engine never backtracks.

## Why an NFA?

Backtracking engines (Python `re`, PCRE, JavaScript) try one alternative at
a time and rewind on failure, which is exponential in the worst case. The
lockstep simulation tracks *all* alternatives simultaneously; since there
are at most `S` NFA states, matching costs at most **O(S × n)** for text of
length `n` — always, for every pattern.

The classic pathological pattern `(a?){28}a{28}` against `"a" × 28`:

| engine | time |
|---|---|
| Python `re` (backtracking) | 11.3 s |
| `ren` (this engine) | < 1 ms |

`make test` includes this benchmark (at N=30, ~8 µs) plus an 8 MiB scan.

## Pipeline

1. **Parse** — recursive descent over the pattern, producing an AST
   (`parse_alt` → `parse_cat` → `parse_rep` → `parse_atom` in `regex.c`).
2. **Compile** — Thompson's construction turns each AST node into an NFA
   *fragment*: a start state plus a list of dangling out-arrows. Fragments
   are wired together with `patch`/`append`; the dangling-pointer list is
   threaded through the unset pointer fields themselves (Russ Cox's trick,
   so construction is allocation-free beyond the states). Counted repeats
   `{m,n}` compile by expansion, capped by a 50 000-state limit.
3. **Simulate** — two state lists (current and next). Epsilon edges and
   zero-width assertions are resolved by `addstate`, which follows `split`
   states recursively; a per-state generation stamp deduplicates states in
   O(1) and makes epsilon cycles like `(a*)*` terminate. Unanchored search
   just re-injects the start state at every position (equivalent to a
   `.*?` prefix), returning at the first position where the match state
   becomes live.

## Supported syntax

| syntax | meaning |
|---|---|
| `abc` `\.` | literals; backslash escapes any metacharacter |
| `.` | any character except newline |
| `[a-z]` `[^…]` `[]a]` | classes, ranges, negation, leading `]` literal |
| `\d \D \w \W \s \S` | digit / word / space classes (also inside `[…]`) |
| `\n \t \r \f \v \a \e \xHH` | control and hex escapes |
| `*` `+` `?` | zero-or-more, one-or-more, optional |
| `{m}` `{m,}` `{m,n}` | counted repetition (counts ≤ 1000) |
| `(…)` `\|` | grouping and alternation |
| `^` `$` | start / end of text |
| `\b` `\B` | word boundary / non-boundary |

Not supported: capture-group extraction (matching is boolean),
backreferences (`\1` — provably impossible in a finite automaton),
lookarounds, lazy quantifiers (no effect on whether a match exists),
and UTF-8 (matching is byte-based). Unsupported PCRE constructs like
`(?:…)` are compile errors, not silent misbehavior.

## Build and use

```sh
make            # builds the `ren` CLI
make test       # builds and runs the 97-case test suite + benchmarks
```

```sh
ren '\bcat\b' 'the cat sat'          # substring search (default)
ren -a '[0-9]{3}-[0-9]{4}' 555-0199  # anchored: whole text must match
printf 'a@b.com\nnope\n' | ren -g '\w+@\w+\.\w+'   # grep mode on stdin
ren -d 'a(b|c)*'                     # dump the compiled NFA
```

Exit status: 0 = match, 1 = no match, 2 = bad pattern/usage.

### Library API (`regex.h`)

```c
char err[256];
Regex *re = re_compile("(ab|c)+$", err, sizeof err);
if (!re) { fprintf(stderr, "%s\n", err); return 1; }
re_search(re, "xxcab");   /* 1: substring match  */
re_match(re, "abc");      /* whole-string match  */
re_free(re);
```

## References

- Ken Thompson, *Regular Expression Search Algorithm*, CACM 11(6), 1968.
- Russ Cox, [*Regular Expression Matching Can Be Simple And Fast*](https://swtch.com/~rsc/regexp/regexp1.html), 2007.

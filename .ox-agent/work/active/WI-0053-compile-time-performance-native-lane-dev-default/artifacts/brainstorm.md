# WI-0053 — Brainstorm: native lane as the dev default

Discovery anchors stand: native ~40ms vs C ~920ms vs go ~260ms on
hello-scale. The question is not *whether* native is the dev lane but
*when and how loudly* the default flips while 42 carve entries remain.

## Fork 1 — flip timing

- **A. Flip now, carve-fallback** (recommended): `oxl build`/`run`/`test`
  default `--target native` immediately; carved sources fail with the
  existing loud `native carve: <reason>` diagnostic — NO silent C-lane
  fallback (silence hides the frontier; the carve list is the to-do
  list, not a permanent feature). `OXL_TARGET=c` env + `--target c`
  flag escape back. CI parity gate keeps exercising the C lane, so
  bit-parity coverage doesn't regress.
- B. Wait for carve→0: honest but unbounded — the carve tail
  (19 `reload [sN]`, 8 `no layout`, ~15 `oxl_main`/misc) has no ETA,
  and devs get zero benefit meanwhile.
- C. Per-invocation opt-in (`--target native` stays opt-in): status quo;
  fails the WI's entire premise.

## Fork 2 — fallback semantics on carve

- **A. Hard fail + hint** (recommended): carve diag prints
  `retry with --target c`. Keeps the fail-closed contract from
  WI-0049's design (the encoder already prefers ud2+diag over wrong
  code).
- B. Auto-fallback with warning: friendlier but teaches users to
  ignore the warning, and doubles build time exactly on the files
  where the warning fires.
- C. Silent fallback: rejected — invisible correctness frontier.

## Fork 3 — the "real project" measuring stick

- **A. The compiler itself** (recommended): `oxl build cmd/oxl` is a
  ~40-package std-heavy build we already fixpoint. Time check/emit/
  link phases separately; `x86drv` isolates codegen. This is the
  honest medium-project anchor — if it beats go building an
  equivalent LOC program, the claim holds.
- B. Synthetic multi-package fixture: controllable but invented —
  weaker evidence for docs.
- C. Both: A now, B only if A reveals noise we can't attribute.

## Fork 4 — build caching scope

- **A. Defer entirely** (recommended): measure first; a ~40ms hello
  build has no caching problem. Revisit only if Fork-3 shows
  std-lib emit dominating real builds.
- B. Std-object cache now: complexity (manifest hashing, invalidation)
  before need is proven.

## Recommendation

1A + 2A + 3A + 4A. The flip is a driver default + docs change; the
carve list continues retiring under WI-0049's remaining work and the
diagnostics keep the frontier visible. WI-0047's bundled ld lands
independently and only improves the story.

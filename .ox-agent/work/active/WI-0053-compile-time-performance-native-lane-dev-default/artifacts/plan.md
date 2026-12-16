# WI-0053 — Plan: native dev default

## P53.1 — driver flip + carve hint

**Goal**: `target_lane()` defaults to `native`; `OXL_TARGET=c` /
`--target c` escape; carve diag gains the retry hint.

1. `target_lane()`: absent `--target` → `OXL_TARGET` env if set
   (validated same as flag), else `"native"`. Flag boundary at
   main.oxl:97 untouched.
2. Carve path (`native.lower` diag sites in main.oxl ~398-425):
   append `; retry with --target c` to the failure print.
3. Gate: `oxl build tests/fixtures/<carved>.oxl` fails loudly in
   default mode, builds under `--target c`;
   `OXL_TARGET=c oxl build` == today's bytes.

## P53.2 — measure + docs + ship gate

**Goal**: the honest anchor recorded; docs state the new semantics.

1. Phase-time `oxl build cmd/oxl` (check / emit / link splits —
   `x86drv` isolation if link dominates); compare `go build` of
   equivalent LOC on the same box; record both in
   `docs/site/performance.mdx`.
2. Docs: getting-started + language pages — new default, escape
   flag/env, carve diagnostic sample.
3. Gate: hello ≤100ms cold; suite+fixpoint green; PR ships.

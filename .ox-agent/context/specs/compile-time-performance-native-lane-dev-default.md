# WI-0053 — Spec: native lane as dev default

## Scope

Flip the driver's default lane from C to native for `oxl build`,
`oxl run`, `oxl test`; measure `oxl build cmd/oxl` as the medium-project
anchor; document the new semantics. NO build caching, NO arm64
(WI-0046), NO bundled-ld (WI-0047) — those are separate items.

## Contracts

- **Default resolution**: when `--target` is absent and `OXL_TARGET`
  is unset, `target_lane()` returns `"native"` only on hosts where
  `native_default_ok()` permits it (currently Linux x86-64); other
  hosts keep selecting `"c"`. `OXL_TARGET=c` or `--target c` select
  today's C path verbatim everywhere. Explicit `--target js|llvm|c`
  unchanged.
- **Carve semantics (ADR-0038)**: a source the native lane cannot
  emit exits non-zero with `native carve: <reason>` and a
  `retry with --target c` hint. No silent lane switch, no
  auto-fallback warning.
- **`--emit-only`, `--emit-obj`, `--triple`, LSP/fmt/getmod**:
  unaffected (they already route per-flag).
- **Docs**: getting-started/language/performance pages state the new
  default, the escape flag/env, and the carve diagnostic.

## Acceptance

- `oxl build bench/corpus/hello.oxl` ≤ ~100ms cold on the dev box
  (baseline ~40ms).
- `oxl build cmd/oxl` (the compiler itself) phase-timed
  check/emit/link; total within ~1.5× `go build` of an equivalent-LOC
  go program on the same box — recorded in the performance page.
- Carved fixture fails loudly in default mode and builds under
  `--target c`.
- Suite green incl. fixpoint; `tests/run.sh`'s native-parity table
  unchanged (C lane still exercised there).

## Non-goals

- Carve-list retirement (WI-0049 remainder)
- arm64 native objects (WI-0046)
- bundled ld / cc-driver removal (WI-0047)
- build caching / incremental emit (only if Fork-3 measurement
  demands — then a follow-up WI, not this one)

## Risks

- User scripts relying on default=C break on carve → mitigated by
  loud diag + `OXL_TARGET=c`.
- Driver flag-parse order bugs could let a program's own `--target`
  hijack the lane — existing flag-boundary comment at main.oxl:97
  documents the rule; keep tests asserting it.

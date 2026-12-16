# ADR-0038: native lane becomes the dev default; carve fails loudly, never silently

Status: accepted (WI-0053, #386) — 2026-12-16

## Decision

`oxl build`, `oxl run`, and `oxl test` default to `--target native`
while the carve list is non-empty. A carved source **fails** with
`native carve: <reason>` plus a `retry with --target c` hint — it
never silently switches lanes. `--target c` / `OXL_TARGET=c` escape
back; the C lane remains the release-parity lane and keeps full CI
coverage.

Supporting bindings:

- **The carve is a frontier, not a feature.** Loud failure keeps the
  remaining entries visible as a to-do list; silent fallback would
  hide regressions and double build time exactly where it fires.
- **Fail-closed is the established contract.** The encoder already
  prefers ud2+diagnostic over wrong code (WI-0049); the same posture
  applies at the driver level.
- **Measured, not aspirational.** Native ~40ms vs C ~920ms vs go
  ~260ms on hello-scale (WI-0053 discovery). The acceptance gate is
  `oxl build cmd/oxl` — the compiler itself as the honest
  medium-project anchor — within ~1.5× of `go build` on equivalent
  source size.
- **No build caching yet.** Fork-4 defers std-object caching until
  phase-timed measurement shows where a real build actually spends.
- **WI-0047 orthogonal.** Bundled ld removes the cc-driver link step
  when it lands; the flip does not wait for it.

## Consequences

- Users on the carve frontier see one-line diagnostics, not wrong
  binaries or mystery slowdowns.
- Every carve retirement immediately widens the default's coverage —
  no flag day needed when the list empties.
- CI's C-lane parity gate becomes the *only* place most carved
  fixtures still exercise the C lane — the parity signal is
  preserved deliberately.
- Risk: a user's first build hits a carve they didn't know existed.
  Mitigation: the diagnostic names the reason and the escape flag.

# WI-0045 shipping — native backend phase 2 (x86-64 + ELF end-to-end)

## Release notes

`oxl build --target native` emits a real ELF64 relocatable object and
links it with host `ld` against a prebuilt `target/liboxlrt.a` — no C
compiler on the emitted-program path (only the one-time archive build
and optional sqlite shim use `cc`). Interface dispatch (`callv`),
SysV call marshalling including stack tails and rax:rdx pair returns,
sret aggregate returns, and `oxl test --target native` all work.
Susp-family ops (`susp`, `defer*`, `clos*`) emit a loud
`fork-6 carve` diagnostic under the activated carve (ADR-0031 C6);
their corpus files are tagged in `tests/native_carve.txt` and the
remainder is re-filed as WI-0049.

## Rollout evidence

- `tests/run.sh ./target/oxl` — ALL TESTS PASSED locally
- Native-lane gate: 5/5 parity vs the C lane (stdout + exit code,
  byte-exact), 101+ carve refusals, clean tripwire incl. crash
  detection, `.o` double-emit `cmp` determinism, emit-surface checks
- `native-obj-xhost` (ubuntu + macOS emit legs) +
  `native-obj-compare` byte-compare in CI
- Focused suites: `native_x86_test` 11/11, `native_lir_test` green
- Review: two independent subagent reviews actioned (dispositions on
  PR #362); CodeRabbit auto_review disabled by repo config — verdict
  path substituted per standing policy

## Rollback

- Revert PR #362 — the native lane is opt-in (`--target native`);
  the C lane, JS lane, and LLVM lane are untouched
- `tests/native_carve.txt` and `stage0.sh rt` are additive; removing
  the target flag restores prior behaviour with no state migration

## Outstanding gates

- Human ship-gate: the shipping → shipped edge files IN-#### for the
  merge/deploy decision
- CI must be green on the merge head before merge

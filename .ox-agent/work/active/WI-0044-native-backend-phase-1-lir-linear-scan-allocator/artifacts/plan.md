# WI-0044 plan — native backend phase 1: LIR + linear-scan allocator

Spec: `artifacts/spec.md`. Design: ADR-0029. Recon:
`context/references/lir-regalloc-recon.md`.

Single sequential implementation — one package, ordered so every
stage is independently testable before the next builds on it.

## Stages

- **S1: LIR types + dump skeleton** (`native/lir.oxl` part 1)
  Op enum, operand kinds (vreg/preg/imm/slot/global), `LirOp`,
  `LirBlock`, `LirFn`, `LirProg`; flat-listing `dump(f)` printer.
  Test: `lir_test.oxl` golden dump on hand-built LirFn.
- **S2: lowering — scaffold + statements** (`lir.oxl` part 2)
  `lower(r: check.CkRes) -> LirProg` walking items via `check.*`
  helpers; CFG construction for let/assign/expr/if/for/break/
  continue/scope/ret; loud `lir: unsupported` diag per uncovered
  node kind (exhaustiveness contract).
  Test: lowering dumps for a statement corpus.
- **S3: lowering — expressions + calls** (`lir.oxl` part 3)
  arith/logic/cmp at explicit widths, literals, field/index/slice
  access, address-of, enum layout `{tag,pad,payload}`,
  `call_direct`/`call_indirect`, multi-return ret-struct
  convention (retk=2), select/defer/match lowering; `frame_*` ops
  + fallback diag for susp surfaces.
  Test: expression/call corpus dumps.
- **S4: live intervals + linear-scan** (`regalloc.oxl`)
  position numbering, interval build (def + ordered uses),
  `RegFile`/`RegSpec` parameterization, furthest-use eviction,
  spill-slot + reload insertion, frame layout with 16-byte call
  edge alignment.
  Test: `regalloc_test.oxl` on synthetic RegFile — spill stress,
  call clobber, loops, multi-block CFG.
- **S5: lirverify** (`lir.oxl` or `verify.oxl`)
  `verify_lir(f, a) -> []Diag` — vreg locations complete, no
  live-overlap preg collisions, reload dominance, slot
  uniqueness/alignment, CFG edge consistency, ret termination.
  Test: negative-case tests asserting each diag kind fires.
- **S6: `--emit lir` wiring + snapshot** (`codegen.oxl`,
  `cmd/codegen` import, `native.oxl` surface)
  `emit_lir(r, testm, only) -> str` (lower → optional alloc view →
  verify → dump); `--emit` arg accepts `lir`; regen
  `bootstrap/stage0/oxl.c`.
  Test: `--emit lir` smoke on corpus files; snapshot freshness.
- **S7: suite section** (`tests/run.sh` + fixtures)
  `sect()`-marked LIR section: corpus dump determinism
  (re-run diff), lirverify over every fixture, allocator
  invariant assertions; wall-budget per ADR-0023.
  Test: the section itself inside the full suite run.

## Dependency order

S1 -> S2 -> S3 (lowering grows coverage) -> S4 (allocates lowered
fns) -> S5 (verifies S2+S4 output) -> S6 (wires it all to the dev
driver) -> S7 (suite gate).

## Acceptance (from spec)

1. `tests/run.sh` green incl. LIR section
2. `oxl test bootstrap/codegen/native` green
3. `--emit lir` byte-identical on re-run + across lanes
4. lirverify clean on corpus + spill-stress tests
5. C/JS/LLVM emitted output unchanged

## Risks

- S3 is the breadth risk (~55 node kinds) — loud-diag contract
  keeps gaps visible; corpus growth catches misses.
- S4 correctness is unproven until P2 executes bytes — the
  synthetic-RegFile stress suite + lirverify are the phase-1
  substitute; residual risk carried to P2's e2e gate.

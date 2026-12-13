---
covers:
  - bootstrap/codegen/native/**
  - bootstrap/codegen/codegen.oxl
  - bootstrap/cmd/codegen/**
  - bootstrap/stage0/oxl.c
  - tests/**
---
# Spec — WI-0044: native backend phase 1, LIR + linear-scan allocator

Status: draft for review
Parent: WI-0043 spec/ADR-0027 (milestone); design ADR-0029.

## Problem

Every native compile pays `codegen -> C text -> cc -> link`. The
milestone replaces it with `CkRes -> LIR -> regalloc -> ISA encoder
-> object writer -> linker`. This phase delivers the first two
layers — the target-independent representation all encoders share
and the allocator that maps it onto a register file — verified at
LIR level before any instruction encoding exists.

## Scope

In:

- `bootstrap/codegen/native/lir.oxl` — LIR types, `CkRes` lowering,
  flat-listing dump, `lirverify` invariant pass.
- `bootstrap/codegen/native/regalloc.oxl` — live-interval build,
  linear-scan allocation, spill insertion, frame layout; register
  file parameterized (`RegFile`).
- `bootstrap/codegen/native/native.oxl` — package surface:
  `emit_lir(r, testm, only) -> str` + lane entry points.
- `bootstrap/codegen/codegen.oxl` — `--emit lir` test hook beside
  `c|js|llvm` (dev driver only; `cmd/oxl` driver untouched — no
  `--target native` this phase).
- Tests: `native/*_test.oxl` unit tests + `tests/` LIR-dump
  differential section + suite wiring (`run.sh`, lane slug).
- `bootstrap/stage0/oxl.c` regeneration (package enters the
  fixpoint through the `cmd/codegen` import).

Out:

- Any instruction encoder or object writer (P2+).
- `--target native`, link stage, runtime archive (P2+).
- Susp frame+poll lowering — `frame_*` ops + fallback diag only.
- Changes to the C/JS/LLVM emit lanes beyond the `--emit` hook.

## Contracts

### LIR (ADR-0029)

- Flat machine-close 3AC over basic blocks; phi-free (lowering
  emits copies). Op set (each op explicitly width-tagged where
  meaningful): `mov`, `imm`, `ld`, `st`, `lea`, `bin` (add/sub/
  mul/div/mod/and/or/xor/shl/shr/ushr/cmp ops, signed+unsigned
  variants distinct), `fbin` (f64 arith + fcmp), `bra`, `brf`,
  `switch` (jump-table descriptor), `call_direct`, `call_indirect`,
  `ret`, `frame_*` (susp representation), `dbg` (source marker,
  zero-cost, keeps dumps traceable).
- Operands: vreg `%vN`, preg `%pN` (post-alloc only), imm, stack
  slot `[sN]`, global/label refs. All widths explicit.
- Lowering consumes `CkRes` items via the same `check.*` surface
  the C lane uses (`nk`, `fnsv`, `retk`, `fn_qname`, `sl_has`,
  `env_new`, `subst`/`insts` inst context). Coverage is the full
  spec list: int/float/byte arithmetic, load/store/address-of,
  branches/switches/match, direct/indirect/interface calls,
  multi-return via ret-struct convention, enum `{tag,pad,payload}`,
  let/bind/let2/assign/expr/if/for/defer/ret/break/continue/scope/
  unsafe/select. Unlowerable susp surfaces emit the C-lane
  fallback diagnostic — never a silent miscompile.
- Exhaustiveness contract: lowering either produces LIR for a node
  kind or raises a loud `lir: unsupported` diagnostic — silent
  drops are a correctness bug class, not an option.

### Deterministic dump

`emit_lir` prints: `fn <qname>(<params>) -> <retk>` header, blocks
`bN:` one op per line, vregs `%vN`, pregs `%pN` only in the
post-allocation view (`--emit lir-alloc`, the `emit_lir_alloc`
surface). Byte-stable: same `CkRes` -> same bytes on every host.

### Regalloc

- `alloc(f: LirFn, rf: RegFile) -> Alloc` — live-interval build at
  use-position granularity, linear-scan, furthest-next-use
  eviction, spill-reload insertion, frame layout.
- `RegFile { gp: []RegSpec, fp: []RegSpec }`, `RegSpec { id, name,
  cls, width, callee_saved }` — target files supplied by P2/P3;
  tests use a synthetic file.
- Frame layout: spill slots + ret-struct slot + susp-frame area,
  16-byte alignment at every `rt_*`/extern call edge
  (SysV/Apple-ARM64/Win64 unified rule), slot ids `[sN]` stable in
  allocation order for dump determinism.

### lirverify

`verify_lir(f: LirFn, a: Alloc) -> []Diag` — every vreg has a
location; overlapping live intervals never share a preg; spill
reloads dominate their uses; frame offsets unique and aligned;
block successors/predecessors consistent; ret paths terminated.
Called by `emit_lir` (dev assert) and by unit tests — this is the
phase-1 oracle.

### Tests

- `oxl test bootstrap/codegen/native` — unit tests: op dump
  golden, lowering spot-checks per node family, allocator tests on
  the synthetic RegFile (spill stress, call clobber, loop
  intervals, multi-block CFG), lirverify negative tests.
- `tests/` LIR section: `--emit lir` corpus dumps — deterministic
  re-run diff (same file twice -> identical bytes) + invariant
  assertions via lirverify over every corpus program. Sections
  follow ADR-0023 `sect()`/budget conventions.
- Package compiles under all three lanes (C/JS/LLVM) — the phase
  gate from the parent spec.

## Acceptance

1. `tests/run.sh` fully green including the new LIR section.
2. `oxl test bootstrap/codegen/native` green.
3. `--emit lir` output byte-identical across repeated invocations
   and across lanes that embed the package (fixpoint-adjacent
   determinism).
4. lirverify clean on the whole corpus incl. spill-stress tests.
5. No change to C/JS/LLVM emitted output (emit surface untouched
   except the new flag).

## Risks

- AST breadth (~55 node kinds) — mitigated by the loud-diagnostic
  exhaustiveness contract + corpus coverage.
- Allocator subtlety without executable bytes — mitigated by
  lirverify + synthetic-RegFile stress tests; the real
  end-to-end oracle arrives in P2.
- Snapshot regen churn — expected; same flow as prior lane work.

## Amendment — review-fix decisions (2025-12-11)

Recorded during the PR #350 review cycle; these clarify semantics the
original spec left implicit.

- **defer is fn-scoped** (matches the C lane's `rt_defer_drain_to` at
  fn-entry mark): `deferr` drains the entire pending set before every
  `ret`, including the implicit fn-end ret. Scope exit never drains;
  `lpop` rolls the popped scope's pending count into the parent so a
  later ret still drains defers registered in closed scopes. The
  `deferr` aux operand is informational — the runtime drains to the
  mark, so a loop-body defer registered N times drains N times.
- **`&&`/`||` value diamond**: the `1` materialization lives on the
  true edge, `0` on the false edge, and the join block stays bare.
- **Aggregate scrutinee binds** (`match s { v => ... }` on a
  non-scalar): the bound name gets a private slot + `copy`, never a
  reference to slot 0.
- **`nslot` sizes tracked**: `LirFn.slotw[]` records byte size per
  lowering slot; `Alloc.slota[]` gives the frame offset map
  (lowering slots 8-aligned, spill slots 8B each in the tail);
  `Alloc.frame` covers the whole footprint, not just spills.
- **Type-position operands** (`mkslice`/`new`/type builtins) are not
  value-lowered; a `Node.Ty` in genuine value position is a loud
  `diags:` entry, not a silent zero.
- **verify_lir** runs pre-alloc inside `emit_lir` (spec/ADR-0029
  dev-assert) and post-alloc in `emit_lir_alloc`; `brc` counts as a
  terminator. The verify subset stays structural (block graph,
  terminator placement, width tags) — full SSA-dominance and
  frame-offset checks are P2's ABI-contract extension.
- **retk2** returns `[T, err]`: first value in the first ret reg,
  error in the second — the concrete reg binding is P2's encoder
  contract, the LIR only fixes operand order.

# Recon: LIR + linear-scan allocator (WI-0044, phase 1 of #335)

Scope: phase 1 only — `bootstrap/codegen/native/` skeleton: LIR types,
lowering from `CkRes`, linear-scan regalloc, frame layout. No encoder,
no object writer, no codegen bytes. Complements
`native-backend-recon.md` (milestone-level seam analysis).

## Input shape the lowering consumes

`check.check_file/check_src -> CkRes { ck: own Ck, items: []It }` where
`It { node: own parser.Node, mod: str, file: str }` — items are
*checked AST nodes*, not a separate IR. All three existing lanes walk
`parser.Node` directly through `check.*` helpers:

- `check.nk(node) -> int` — numeric kind discriminator (24 = Fn)
- `check.fnsv[fi]` — signature table (params, retk, typarams)
- `retk` convention: 0 void, 1 single, 2 `[T, err]` multi-return —
  the lane emits a ret-struct for retk=2 (LIR must model this)
- `check.fn_qname(ck, mod, recv, name)` — canonical symbol names
- `check.sl_has(ck.susp, qn)` — susp-fn membership (frame+poll set)
- `check.env_new()` — scoped-env helper used by all lanes
- monomorphization: `g.subst`/`g.insts`/`g.inst_done` per-Fn
  instantiation context (`T` → concrete inside inst)

`parser.Node` is a ~55-variant enum; the checked surface the LIR must
cover (from the spec): arithmetic (wrap-on-overflow int, IEEE-754
float, unsigned byte), load/store/address-of, branches/switches,
direct/indirect calls, multi-return via ret-struct, enum
`{tag,pad,payload}` layout, susp frames. Statement kinds needing
lowering: Let/Bind/Let2, Assign, ExprStmt, If, For, Match, Select,
Defer, Ret/Break/Continue, Scope, Unsafe, Spawn/Go/GoIn (susp
family — phase-1 fallback diag if unlowerable).

## Emit seam for phase 1

`codegen.run()` in `bootstrap/codegen/codegen.oxl:6884` parses
`--emit c|js|llvm` and calls `emit*(r, testm, only) -> str`. Phase 1
adds `--emit lir` calling `native.emit_lir(r, testm, only) -> str` —
a deterministic textual LIR dump. That dump IS the differential test
harness: same source → same LIR bytes on every host/lane (the
byte-determinism gate applied one layer up from objects).

Wiring requirement: `bootstrap/cmd/codegen` (dev driver) imports
package `native`; the oxl driver `compile_res()`/`target_lane()`
stays untouched in phase 1 (no `--target native` yet — that's P2).

## Allocator scope (spec contract)

- Classic linear-scan over LIR basic blocks: live intervals per vreg,
  assignment to physical regs + stack slots, spill insertion
  (furthest-use policy), caller/callee-saved sets per ABI.
- Frame layout: spill slots + ret-struct + susp-frame area sized by
  the allocation; every `rt_*` edge call site keeps the platform
  16-byte stack alignment (SysV/Apple-ARM64/Win64 all agree).
- Phase 1 is target-agnostic: the allocator's register file is a
  parameterized `RegClass`/`RegFile` description so x86_64 and
  AArch64 encoder phases plug in their own files.

## Snapshot/fixpoint implication

`bootstrap/codegen/native/*.oxl` compiles into the driver only if
imported — wiring `--emit lir` puts the package into the stage0
fixpoint, so `bootstrap/stage0/oxl.c` must be regenerated in the PR
(snapshot freshness is CI-gated, same as WI-0022's lane work).

## Test surface

- `native/lir_test.oxl` + `native/regalloc_test.oxl` — `fn test_*`
  unit tests run by `oxl test bootstrap/codegen/native`
- LIR-level differential: `tests/` fixture(s) dumping `--emit lir`
  for corpus programs and asserting invariants — every vreg assigned,
  no overlapping live intervals share a preg, deterministic dump
  bytes, ret-struct lowering for retk=2.
- The suite's lane-list mechanics (`tbsrc`/`rb` slugs) cover the
  package-compile gate (C/JS/LLVM lanes all compile `native`).

## Risks specific to phase 1

- AST surface breadth: ~55 Node variants; the lowering must be
  exhaustive or fail loudly per node kind (never silently drop).
- Live-interval correctness without codegen: verified by a
  `lirverify` pass (interval overlap/preg-collision checks) — the
  phase-1 oracle since there are no bytes to execute yet.
- Susp lowering is P2-gated per spec: phase-1 LIR *represents* susp
  fns (frame ops) but fallback diag is the contract if unlowerable.

# WI-0044 discovery — LIR + linear-scan allocator (phase 1)

Parent: WI-0043 milestone (spec.md/plan.md), ADR-0027, ADR-0028.
Phase scope: LIR types + CkRes lowering, linear-scan regalloc, frame
layout. No encoder/object writer. Gate: differential LIR-level tests;
package compiles in all three existing lanes.

## Findings

- Input is checked AST, not IR: `CkRes{ck, items:[]It}`, `It.node` is
  `parser.Node` (~55 variants). All lanes walk it via `check.*`
  helpers (`nk`, `fnsv`, `retk`, `fn_qname`, `sl_has`, `env_new`).
- retk 0/1/2 convention drives multi-return: retk=2 emits a
  ret-struct — LIR must model it explicitly (call edges + lowers).
- Monomorphization context is per-Fn (`subst`/`insts`/`inst_done`) —
  the lowering inherits instantiated concrete types inside insts.
- Emit seam for the phase-1 oracle: add `--emit lir` beside
  `c|js|llvm` in `codegen.run()` producing a deterministic LIR dump —
  the differential gate without object bytes.
- Allocator is target-agnostic: parameterized RegFile so x86_64 and
  AArch64 phases each plug in their register file (spec contract).
- Package must be imported by `bootstrap/cmd/codegen` to enter all
  three lanes' compile path — that puts it in the stage0 fixpoint →
  `bootstrap/stage0/oxl.c` regen rides the PR.
- Susp: phase-1 LIR represents susp fns (frame ops), but the spec's
  fallback diag covers unlowerable susp surfaces.

## Specs/records consulted

- WI-0043 spec.md (phase-1 acceptance), plan.md (P1 scope + gate)
- ADR-0027 (LIR→regalloc→encoder→writer layering), ADR-0028 (rt archive)
- ADR-0005 driver monolith, ADR-0006 fixpoint determinism
- ADR-0013 emit-lane precedent, ADR-0023 test budgets
- context/references/native-backend-recon.md (milestone seam)
- NEW: context/references/lir-regalloc-recon.md (phase-1 recon)

# ADR-0029: Phase-1 LIR is machine-close 3AC; allocator is use-position linear-scan with furthest-use spilling over a parameterized RegFile

Status: accepted (WI-0044) — 2026-12-11

## Decision

Phase 1 of the native backend (ADR-0027) lands `bootstrap/codegen/native/`
with two design commitments:

**LIR form.** A flat, machine-close three-address code: basic blocks
of `mov/ld/st/lea`, `bin{op,width}`, `cmp`+`br/brf/bra`,
`call_direct`/`call_indirect`, `ret`, `frame_*` ops for susp
representation, and `phi`-free edges (lowering resolves copies).
Operands carry explicit widths (8/16/32/64, f64) so each encoder
phase lowers LIR ops ~1:1 and the register allocator sees real
operand constraints. Virtual registers `%vN` are the only value
names pre-allocation.

**Allocator.** Linear-scan over use-position-granularity live
intervals: every op numbered, intervals carry def position + ordered
use positions (holes are real holes), furthest-next-use eviction
(Poletto), spill-reload insertion at dominance-correct positions.
The register file is a parameterized `RegFile` (gp/fp classes,
caller/callee-saved split, widths) so x86_64 (WI-0045) and AArch64
(WI-0046) plug in their own files; phase-1 tests run against a
synthetic file, isolating allocator correctness from any ISA.

## Forks resolved

1. **Machine-close over mid-level ops** — aggregate/AST-close ops
   would push semantic lowering into each encoder (duplicated per
   ISA) and hide register pressure from the allocator.
2. **Use-position intervals over coarse def..use ranges** — required
   for precise spill/reload placement and call-clobber handling;
   coarse ranges misallocate around calls.
3. **Furthest-use over constrained/coloring variants** — the spec's
   fast-path disposition: linear-scan + peephole is the default
   emit path; the opt-tier seam is reserved, not built.
4. **Susp represented, not lowered** — LIR carries `frame_*` ops on a
   declared frame; real frame+poll lowering is the P2 gate, and
   unlowerable susp surfaces emit the C-lane fallback diagnostic
   (spec contract — never a silent miscompile).
5. **Flat-listing dump format** — `--emit lir` prints one op per
   line with explicit vregs; byte-stable for the fixpoint culture
   and diff-friendly for the differential test corpus.
6. **`lirverify` lives in-package** — the invariant checker (every
   vreg located, no live-overlap preg collisions, reload dominance,
   frame slot uniqueness/alignment) is a lane asset called from
   `--emit lir` and unit tests, not test-only scaffolding.

## Consequences

- `bootstrap/codegen/native/` compiles into every lane (imported by
  `bootstrap/cmd/codegen` for `--emit lir`) → enters the stage-0
  fixpoint; snapshot regen rides the phase-1 PR.
- Encoders in P2/P3 lower LIR ops ~1:1 — encoder complexity stays
  in the ISA layers where the spec wants it.
- The differential LIR dump becomes the cross-host determinism gate
  one layer above objects; object byte-determinism (ADR-0006
  extension) is still enforced from P2 onward.

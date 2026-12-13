# WI-0044 brainstorm — LIR + linear-scan allocator

Direction fixed by ADR-0027 + WI-0043 spec. Forks below are inside
that direction; dispositions decided by delegated authority
(Jesse: pick what you recommend for build/dev/runtime perf on all
platforms; direction input IN-0020 already delegated likewise).

## Fork 1 — LIR op granularity

- **A (DECIDED): machine-close three-address code.** Ops are
  ISA-agnostic but machine-shaped: `mov/ld/st/lea`, `bin{op,w}`,
  `cmp+br/bra/brf`, `call_direct/call_indirect`, `ret`, `phi-free`
  flat blocks with explicit operand widths (8/16/32/64 + f64).
  Encoder phases then lower each LIR op 1:1-ish; regalloc sees real
  operand constraints; the dump is auditable line-by-line.
- B: mid-level ops closer to AST (e.g. `call` carrying arg nodes,
  aggregate ops). Rejected — pushes semantic lowering into each
  encoder and duplicates it per ISA; regalloc can't see through
  aggregate ops to real register pressure.

## Fork 2 — live-interval construction

- **A (DECIDED): use-position granularity.** Every LIR op gets a
  position number; intervals record def pos + ordered use positions;
  holes between uses are real holes. Needed for correct
  furthest-use spilling and call-clobber handling (calls are use
  positions that force caller-saved evictions).
- B: coarse first-def..last-use block ranges (original Poletto &
  Sarkar). Rejected — can't place spill reloads precisely;
  misallocates around calls; saves little code.

## Fork 3 — spill policy + register file

- **A (DECIDED): furthest-next-use eviction** (Poletto) over a
  parameterized `RegFile` (count, caller/callee-saved split,
  width classes: gp + fp). x86_64 and AArch64 phases supply their
  own files; phase-1 tests use a synthetic file so allocation is
  verified independently of any ISA.
- B: most-constrained-live / graph-coloring hybrid. Rejected —
  violates the spec's fast-path disposition (linear-scan +
  peephole is the default emit path).

## Fork 4 — susp fns in phase-1 LIR

- **A (DECIDED): represent, don't lower.** susp fns appear in the
  LIR as `frame_*` ops on a declared frame object with the rt.c
  executor contract documented; lowering to the real frame+poll
  machine is P2-gated. Unlowerable susp surfaces emit the spec's
  C-lane fallback diagnostic — never a silent miscompile.
- B: full frame+poll lowering now. Rejected — doubles phase scope;
  the spec already allocates that risk to P2.

## Fork 5 — LIR dump format

- **A (DECIDED): flat listing.** `fn name(args) { b0: op; op; ... }` —
  one op per line, explicit vregs (%v12), pregs only post-alloc
  (a second `emit_lir --alloc` view dumps the allocation). Diff-
  friendly and byte-stable = fixpoint-consistent.
- B: s-expressions. Rejected — nesting fights the flat-block
  mental model and diffs worse.

## Fork 6 — verification strategy

- **A (DECIDED): in-package `lirverify` pass.** Walks LIR +
  allocation asserting invariants: every vreg has a location,
  overlapping live intervals never share a preg, spill reloads
  dominate their uses, frame offsets unique + aligned. Called from
  `--emit lir` (dev assertion, behind flag) and from unit tests.
- B: test-only assertion helpers duplicated per test. Rejected —
  the invariant checker is exactly the "compiler for the compiler"
  this phase needs; keeping it in-package makes it a lane asset.

## Result

All forks decided inside ADR-0027's direction — no decision
request needed. Specify turns these into contracts.

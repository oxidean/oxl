# WI-0049 brainstorm — native susp frames (carve closure)

Discovery: `artifacts/discovery.md`. Contract: rt.c's
`RtPoll(frame,task) -> READY|PENDING|CANCEL` executor; C lane
reference = `o_frm_<qn>` + `o_poll_<qn>` per susp inst
(codegen.oxl:5646-5730).

## Fork 1 — staging order

The four carved op kinds are independent deliverables:

- **(a) `k_deferp`/`k_deferr` in plain fns.** rt.c owns the defer
  stack: `rt_defer_mark()` at fn entry, `rt_defer_push(fp, env)` per
  defer (task-scoped stack — survives suspends), `rt_defer_drain_to`
  at exits. Lane work = generate one thunk LirFn per defer site
  (unpacks env, calls the planned callee from the deferp record) +
  mark/push/drain call ops. No new semantics — pure plumbing onto
  an existing runtime surface.
- **(b) `k_clos`.** Closure = env record + callee → boxed callable;
  indirect call through `callv` machinery already built in WI-0045
  ({data,vtab} iface pairs, `call r10`). Self-contained.
- **(c) susp fns — poll machines.** The big piece: susp bodies are
  not lowered at all (lower.oxl:4338 diag); needs frame-struct
  synthesis, resume dispatch, park sites, susp call sites,
  `spawn`/`go`/`goin` task creation (`k_frame` already lowered),
  susp vtab descriptors (`RtSuspDesc`), defer-in-frame drains.

Options:

- **A. Single landing** — all of it in one stage. Rejected: no
  intermediate gate; a susp-machine bug hides behind 100+ corpus
  deltas.
- **B. Staged (a) → (b) → (c)** — each stage closes its carve-list
  subset, oracle-verified independently. Recommended. Defer first
  because susp frames need defer-drain-at-completion anyway; its
  thunk-generation machinery (generated LirFn calling a recorded
  callee) is also a warmup for poll-fn generation.
- **C. susp-first** — the headline feature, but defers inside susp
  fns then arrive late and the biggest surface lands ungated.

**Recommendation: B**, with carve-list delta per stage as the
acceptance signal (ADR-0031's enumerable-hole contract).

## Fork 2 — resume dispatch encoding

A poll fn re-enters at `s<k>` labels via `switch (fr->state)`.

- **A. `k_swt` jump table** — `.rodata` rel32 table + indexed jmp.
  Fast, but a second reloc class in the writer and another op to
  verify; Mach-O/COFF phases inherit PIC table rules.
- **B. cmp/brc chain** — `swt` never reaches the encoder: lower the
  state dispatch to a linear `imm → cmp → brc` chain (existing,
  verified ops). Resume states are small (parks per fn ≈ single
  digits → O(n) chain is fine). **Recommended** — zero new encoder
  surface; `k_swt` can stay carved or lower to the same chain later
  on merit.
- **C. Computed-goto / block-address op** — new LIR concept; the
  executor contract needs none of it. Rejected.

## Fork 3 — frame representation

The `o_frm_<qn>` layout `{RtScope* cur_scope; int state;
RtFrame* child; RtDefer* _dmark; result; params…; spill-joins…}`:

- **A. Synthetic struct type in CkRes** — register `o_frm_<qn>` in
  the checker's struct table so field access reuses `lexpr_field`
  and layout stays in one system. Risk: mutating CkRes post-check
  may violate assumptions (structs map is consulted by other
  passes; field order = emission order).
- **B. Lane-side layout table** — the native lane computes field
  offsets itself (`fnfoff`-style helper keyed by decl), keeping
  CkRes read-only. Frame fields addressed by explicit
  `base+offset` `k_ld`/`k_st` — no checker involvement.
  **Recommended**: mirrors the boundary-type approach (ADR-0013
  fork 4 — layouts from explicit field lists), keeps the lane
  self-contained, and the layout is fixed-header + declared fields,
  easy to assert in tests.
- C. Runtime-side fixed pool — rejected; frame shapes are
  per-susp-fn, can't be a fixed rt.c type.

## Fork 4 — locals across parks

- **A. All locals live in the frame** (C-lane model: params and
  vars are frame fields; vregs are expression temps only).
  Simplest correct rule — no liveness-across-park analysis, no
  partial-promotion bugs. Frame size grows but correctness is
  mechanical. **Recommended** for the first landing; promotion can
  narrow later behind the same oracle.
- **B. Liveness-driven promotion** — only vregs live across a park
  get frame slots. Fewer loads/stores but a subtle analysis feeding
  the highest-risk feature in the lane. Defer to a later opt.

## Fork 5 — park op shape in LIR

At a susp call: build child frame, `fr->child = c; fr->state = k`,
call `o_poll_child`, propagate non-READY. In LIR this is just ops
— `call` + store + `brc`/early-`ret`. Options: emit the sequence
inline at each site (**recommended** — matches C lane, no new ops)
vs a `k_park` pseudo-op expanded later (cleaner dump, extra pass).
Inline wins: the sequence is short and sites are enumerable.

## Disagreements / carry-overs

- `k_swt`'s fate is deliberately open: leaving it carved is
  honest — the corpus gate will show if any non-susp lowering
  still emits it (`lstmt` switch stmts?). If match/switch lower to
  `k_swt` for plain fns, fork 2-B means expanding it in lower, not
  the encoder — flag for spec.
- Defer `assert`/non-`rt_` builtins stay unsupported diags —
  same disposition as WI-0045 (P2 acknowledged the hole).
- `k_clos` interaction with susp capture (closure over frame
  fields) is unexplored — spec must bound it or exclude it.

## Decision-ready summary

Recommended package: staged (defer → clos → susp), cmp/brc resume
dispatch, lane-side frame layout table, all-locals-in-frame,
inline park sequence. No new LIR op kinds expected; the encoder
gains cases for deferp/deferr/frame/clos and the lowering gains a
susp-fn path that emits ordinary ops against a lane-owned frame
layout.

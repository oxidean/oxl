# ADR-0035: implicit per-iteration arena scoping — fail-closed escape analysis + `scope {}` manual control

Status: accepted (WI-0050, #373 / IN-0023) — 2026-12-15

## Decision

Loop bodies get an implicit `rt_scope_enter`/`join_scope` boundary
where lowering can **prove** no arena-allocated value escapes the
iteration. The analysis fails closed: any construct it cannot
clear — aggregate writes to outer variables, appends to outer
slices, arena values in `ret`/`brk`/`cont` positions, captures by
closures or defers — keeps today's whole-fn scoping. `scope {}`
remains the documented manual control for bail cases.

Supporting bindings:

- **Fail closed, always.** A wrong "no escape" verdict is a
  dangling pointer; a wrong "escapes" verdict is only a missed
  optimization. The analysis errs toward the latter everywhere.
- **Bailout preserves observable behavior.** Cases that don't
  verify keep exactly today's reclamation timing — implicit
  scoping only ever *adds* reclamation opportunities, never moves
  one later.
- **Scope boundary placement is per-iteration, not per-statement.**
  One enter/leave pair per loop-body execution; the C lane already
  emits this shape for `scope {}` (codegen.oxl:4664 plain,
  5443 frame). The native lane mirrors it when it gains susp
  bodies (WI-0049).
- **`scope {}` inside a provably-safe loop still wins** — explicit
  boundaries nest inside the implicit one unchanged.
- **Cost accounting:** proven-safe loops pay one scope
  enter/teardown per iteration (O(allocations) at leave,
  bounded); bail-out loops pay exactly what they pay today.
  Numeric-only loops with no calls may skip the boundary
  entirely — nothing exists to reclaim.

## Consequences

- Long-lived loops (daemons, the #373 hmac repro) get bounded
  retention without source changes: measured 1360MB → 312MB peak
  with an explicit `scope {}` — the implicit form recovers the
  same class for free where provable.
- Retained growables (`push` onto outer slices, concatenation
  into outer strings) are the primary bail trigger; users who
  want the accumulation pattern to also reclaim keep the explicit
  `scope {}` + `own` idiom.
- This is the rust/go-hybrid memory posture: automatic bounded
  reclamation where provable (Go ergonomics, no GC), zero added
  cost where unprovable (Rust zero-cost). No per-iteration tax on
  code that allocates nothing.
- WI-0050's spec/plan stages design the escape lattice; the
  verifier (`verify_lir`/ADR-0031) is not the enforcement point —
  correctness lives in the analysis itself, with the carve-list
  idiom (loud diag on unhandled) as the fallback shape.

## Amendment (WI-0050 spec, 2026-12-15)

Two sub-decisions recorded while specifying:

- **Verdict placement: checker-side, shared.** One analysis pass
  in `bootstrap/check` annotates each `Node.For`; all emitting
  lanes (C/LLVM/native) read the same verdict. Rationale: the
  checker owns types plus the borrow/alias substrate
  (`borr_*`/`alias_*`, `node_alias_binds`) — per-lane reanalysis
  would triple the correctness surface. JS lane ignores (GC).
- **Call-arg contract: assumed non-retention.** An arena value
  passed as a call argument is treated as not retained past the
  call — consistent with the existing scope-bound storage model
  (scope-bound values may not live in file-scope/heap shapes,
  check.oxl:4995/7260 family). A callee stashing caller arena
  pointers was already outside the reclamation guarantee. The
  remedy for field breakage is the kill-switch flag plus explicit
  `scope {}`-free idioms; interprocedural retention summaries are
  the declared breadth follow-up, not a v1 gate.

## Amendment (WI-0050 / #411 implementation, 2026-12-16)

The two review-deferred correctness holes are closed in the shipped
implementation:

- **Callee global-write effects are analyzed.** The checker records a
  monotone per-function effect lattice: direct writes of arena-capable
  data into file-scope storage, writes through writable parameter
  storage, and exact static call edges. Unknown, dynamic, extern, or
  otherwise unresolvable callees are opaque and fail closed. After the
  fixpoint, loop verdicts whose callees may retain iteration data in
  file-scope storage are cleared. Scope-observing builtins
  (`curscope`/`mkscope`) are a separate transitive effect and also
  bail, since an implicit boundary would change the observed parent or
  current scope. This narrows the earlier blanket call-arg assumption
  without weakening it: unanalyzable effects still bail rather than
  trust the callee.
- **Spawn ownership is explicit-scope based.** Implicit iteration
  scopes enter through `rt_scope_enter_iter` and carry an implicit
  marker. Task creation walks past only those transient scopes, so a
  task spawned inside a callee joins the first explicit/task scope —
  the pre-WI-0050 ownership shape. An explicit `scope {}` nested in
  the iteration still owns tasks exactly as before; `goin` ownership is
  unchanged.

## Amendment — alias-propagated callee effects

Writable-storage effect provenance is a may-analysis through local
handle copies: param/global bits propagate across reference and
slice-header aliases (`q := p`, `q = p`) and remain set across branch
joins until the binding is shadowed. This keeps transitive callee
writes fail-closed without relying on exact flow precision.

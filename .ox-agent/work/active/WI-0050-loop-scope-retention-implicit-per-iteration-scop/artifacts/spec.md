---
covers:
  - bootstrap/check/**
  - bootstrap/parser/**
  - bootstrap/codegen/**
  - runtime/**
  - tests/**
  - docs/**
---
# Spec — implicit per-iteration scoping (WI-0050, #373)

Status: draft for review
Upstream: ADR-0035 (accepted — answers IN-0023); discovery.md and
brainstorm.md in this WI's artifacts. Issue #373 is the user-facing
report this closes.

## Problem

Non-`own` allocations bump into the current `RtScope` arena;
reclamation happens only at `rt_scope_leave` → `join_scope`
(rt.c:1384 → join_scope). Plain calls emit **no** `rt_scope_enter`
— confirmed in emitted C (`a->a_sc` scope wrapping exists only on
the susp-arg path, codegen.oxl:3860/4030). Every temporary inside a
callee therefore accumulates in the *caller's* arena until fn
return. Long-lived loops retain per-iteration: measured ~3KB/iter
scope-lived in the #373 hmac repro after #374's own-alloc fixes —
300k iterations ≈ 1.3GB RSS vs 312MB with an explicit `scope {}`
wrap. Users must discover and hand-place `scope {}` today.

## Scope

### In

- **Checker-side escape verdict per `Node.For`.** One analysis
  pass in `bootstrap/check` annotates each loop node scope-safe /
  bail. The checker already owns the needed machinery: per-scope
  `env.scopes[sc].gen` name generations, `borr_*`/`alias_*` borrow
  and alias sets (`check.oxl:790+`, `node_alias_binds` :2560,
  `expr_borrows` :2701, `taint_root`), and full type resolution.
  Verdict carrier (node field vs identity-keyed side table) is a
  plan-stage choice; all three lanes read the same verdict.
- **Boundary emission in all native-capable lanes.** Where the
  verdict is safe, each lane emits the per-iteration wrap around
  the loop *body*:
  - C lane (plain ctx): `{ RtScope _scN; rt_scope_enter(&_scN);
    <body>; rt_scope_leave(&_scN); }` — the `Node.Scope` shape at
    codegen.oxl:4664 applied per iteration.
  - C lane (frame ctx): `rt_scope_enter(&fr->scN)` per dispatch —
    codegen.oxl:5443 shape; frame carries a dedicated scope slot.
  - LLVM lane: llvm.oxl:3300/5975 equivalents.
  - Native lane: native/lower.oxl:3492/3717 equivalents — the LIR
    already carries `rt_scope_*` calls; the wrap is two extra ops.
  - JS lane ignores the verdict (GC-managed) — no work.
- **Edge-exit leaves.** `ret`/`brk`/`cont`/`Node.Break`/
  `Node.Continue` crossing the boundary emit `rt_scope_leave`
  before the jump when the analysis cleared the loop — the leave
  is always safe there. (A skipped leave is never a correctness
  bug — `join_scope` restores `tls_scope` and
  `scope_detach_children`/`scope_orphan_free` reclaim abandoned
  scopes at the next outer join — but emitting it keeps
  reclamation tight and matches `scope {}` semantics.)
- **Zero-cost carve-out.** Loops whose bodies cannot allocate
  scope-arena memory (no calls, no arena-typed ops — scalar
  arithmetic only) emit **no** boundary: nothing exists to
  reclaim, so no enter/join cost is paid (ADR-0035 cost
  accounting).
- **Kill-switch.** A compiler flag/env (`--no-implicit-scope` or
  equivalent) disables emission globally — the escape hatch if a
  latent callee-retention bug surfaces in the wild.
- **Tests + fixtures.** New `tests/fixtures/` cases: accepted-loop
  reclamation (bounded RSS), bail cases keep today's timing,
  edge-exit leaves, susp-fn loops, defer/spawn/select bail.
  A retention measurement in the suite (RSS ceiling on the hmac
  repro or a dedicated fixture).
- **Stage0 regen + fixpoint.** Checker/codegen changes are inside
  the self-hosted compiler → snapshot regen, gen0=gen1=gen2
  byte-identical.
- **Docs.** Memory-model docs updated: implicit iteration scoping
  is the default; `scope {}` documented as the explicit control;
  the call-arg retention contract stated plainly (docs/**).

### Out

- Interprocedural escape *summaries* (per-callee "arg retained"
  lattice). V1 accepts the documented call-arg contract below;
  summaries are the breadth follow-up.
- Widening the accept set (e.g. outer-slice `push` recognized as
  copy-owning, `own`-converted escapes). Measurable coverage
  first; widening is driven by coverage data.
- Lazy-initialized scope arenas (skip the `xmalloc(ARENA_CAP)` in
  `rt_scope_enter` until first bump) — a WI-0052-class runtime
  optimization; noted as a risk mitigation, not delivered here.
- `k_swt` jump-table paths, carve-list interplay — orthogonal.
- Susp-specific frame-local liveness promotion (WI-0049 carries
  the frame model; this WI only adds a scope slot use).

## Contracts

- **Verdict (binding):** a `Node.For` is scope-safe iff its body
  contains none of the bail triggers below. Absence of a verdict
  bit == bail == today's emission exactly. Wrong "escapes" verdict
  costs an optimization; wrong "no escape" is a dangling pointer —
  the analysis errs toward bail everywhere (ADR-0035).
- **Bail triggers (any one ⇒ whole-fn scoping, today unchanged):**
  1. Aggregate write whose root name resolves outside the loop
     body and whose type `may_hold_arena` — field store, index
     store, map store, `push`/append, `+` concat assigned out.
     Scalar writes to outer names (counters, accumulators) are
     always safe.
  2. `ret`/`brk`/`cont`/early-exit whose carried value is backed by
     storage allocated earlier in the same iteration, or whose
     arena-backed lifetime the return/edge-exit redirect cannot
     preserve. Operand temporaries produced by the exit expression
     itself are safe: the allocation cursor is redirected to the
     surviving parent before defers and operand evaluation. Scalar
     exits are fine and still get the pre-jump leave.
  3. `defer`, `spawn`, `go`, `goin`, `spawn_blocking`, `select`,
     `susp` ops inside the body — defer env records and task frames
     must outlive the iteration.
  4. Closure/`fn` value capture of an arena-capable loop-local or
     an outer name that the body writes.
  5. Susp parks reachable inside the body (susp-fn frame model —
     park makes iteration state frame-lifetime; bail not redesign).
  6. Any construct the analysis cannot classify — the default is
     bail, matching the carve-list fail-closed idiom (ADR-0031).
- **`may_hold_arena(ty)` (binding):** recursive predicate —
  positive on `str`, `[]T`, `map`, `iface`, `fn` (env record),
  `shared`, `reflect.Value`-class handles, and any
  struct/union/enum transitively containing those; negative on
  scalars, `own T`, `ref`/`mut` borrows of `own`, raw pointers,
  `chan`/`scope` handles (they're runtime pointers, not arena
  payloads).
- **Call-arg contract (binding, documented):** an arena value
  passed as a call argument is assumed non-retained past the
  call. This is consistent with the existing model — scope-bound
  values may not be stored in shapes outliving their scope
  (enforced today for `reflect.Value`, check.oxl:4995/7260
  family). A callee stashing a caller's arena pointer into
  outer storage was already outside the reclamation guarantee;
  v1 documents rather than analyzes this. The kill-switch above
  is the field remedy.
- **Boundary placement (binding):** per-iteration, around the
  body only — loop condition, induction/step, and range/iter
  expressions evaluate outside the boundary (they are evaluated
  once or belong to the loop header scope). Header declarations
  count as outer names.
- **Bailout (binding):** a bailed loop emits byte-identical code
  to today — implicit scoping only ever adds reclamation
  opportunities, never moves one later (ADR-0035).
- **Runtime (binding):** no rt.c changes required — the contract
  reuses `rt_scope_enter`/`rt_scope_leave` semantics as-is,
  including parent/children linkage for cancel propagation and
  `tls_scope` restore in `join_scope`.

## Acceptance criteria

1. **#373 repro closes.** The hmac daemon loop (no `scope {}`
   wrap) runs bounded — RSS ceiling on the 300k-iteration repro
   within ~25% of the explicit-`scope {}` measurement (312MB
   baseline vs 1360MB unscoped).
2. **Zero-cost carve-out verified.** A scalar-only benchmark loop
   (e.g. fib-style arithmetic) emits no `rt_scope_enter` —
   inspectable in `--emit-only` output; perf parity on the
   WI-0051 bench corpus for numeric loops.
3. **Bail correctness.** Every fixture exercising a bail trigger
   produces byte-identical output to the un-scoped build — the
   parity gates in tests/run.sh are the enforcement shape.
4. **Suite green.** tests/run.sh all sections pass on the C lane
   and the native lane; stage0 fixpoint gen0=gen1=gen2
   byte-identical.
5. **Coverage measured.** The emit logs/CI report how many corpus
   loops took the boundary vs bailed — first-landing coverage is
   data for the widening follow-up, not a bar.
6. **Docs.** docs/ memory-model text describes implicit scoping,
   `scope {}` manual control, the call-arg contract, and the
   kill-switch flag.
7. **Kill-switch verified.** `--no-implicit-scope` (or env)
   produces pre-change emission corpus-wide.

## Risks

- **Callee retention assumption.** The call-arg contract is the
  one place v1 trusts the existing model over proof. Mitigation:
  documented contract, kill-switch, and the diagnostics idiom —
  a loud build-time note listing implicitly-scoped loops (opt-in
  verbose flag) gives users an audit trail.
- **Per-iteration enter/join cost** (xmalloc + mu/cv init + join)
  on tight allocating loops — measured via WI-0051 corpus;
  lazy-arena init is the documented mitigation if it regresses.
- **Susp interaction.** Parked tasks whose iteration scope is
  frame-resident must not have their arena freed mid-park — bail
  trigger 5 exists precisely for this; WI-0049's frame tests are
  the regression net.
- **Self-host blast radius.** The checker change runs inside the
  compiler itself — the driver's own loops get implicitly scoped;
  stage0 fixpoint + full suite is the gate. A driver-loop
  miscompile shows as a fixpoint break, not a silent skew.

## Implementation amendment — callee effects and spawn ownership (#411)

The v1 implementation closes the two review-deferred holes rather than
leaving them as permanent gaps:

- Exact static callees contribute to a monotone global-write effect
  lattice. Direct file-scope writes of arena-capable data and writes
  through writable parameter storage propagate transitively; opaque,
  dynamic, extern, or unresolved callees fail closed. Writable-storage
  provenance is a may-analysis through local handle copies, including
  rebound slice/reference aliases, so `q := p` or `q = p` cannot launder
  a callee's write to caller or file-scope storage. Loop verdicts are
  rechecked after the fixpoint and cleared when an effect is possible.
  `curscope`/`mkscope` observations propagate through the same lattice
  because an implicit boundary would otherwise change source-visible
  scope identity and named-scope parentage.
- Implicit iteration scopes are runtime-marked through
  `rt_scope_enter_iter`. Task creation walks past only those implicit
  scopes when no explicit owner was requested, preserving the
  pre-WI-0050 ownership shape without changing explicit `scope {}` or
  `goin` semantics.
- Scope arenas initialize lazily, so entering an iteration boundary
  without allocating stays cheap.
- Return cleanup separates the allocation cursor from the lexical
  scope cursor. Return operands and defers allocate in the surviving
  parent while cancellation continues to observe the live lexical
  chain; frame tasks carry that allocation cursor independently across
  park/resume edges, and task ownership follows it after a return
  redirect.

The broader call-arg retention contract remains: passing writable
caller-owned memory to opaque code is not proof of non-retention, so
opaque callees bail. This amendment supersedes the earlier “no rt.c
changes required” binding for these runtime lifetime mechanisms.

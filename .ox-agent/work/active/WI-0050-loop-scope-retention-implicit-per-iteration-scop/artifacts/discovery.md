# WI-0050 discovery — loop-scope retention (issue #373)

Origin: #373 reports ~7KB/call retention in hmac signing loops
OOMing workers at cgroup ceilings. The own-alloc class shipped in
PR #374; this WI covers the remaining **scope-lived** class.

## Measured (2026-12-14/15, instrumented rt.c counters + RSS)

- `hmac.reset()`-class calls in a `for` loop: ~4.5KB/iter retained
  before #374; ~3KB/iter after — all of it scope-lived (arena +
  scope-heap), surviving until the enclosing fn returns.
- `scope {}` around the loop body: peak 1360MB → 312MB on a
  300k-iteration hmac loop — the boundary mechanism itself works.
- Residual after scoping = own-alloc leaks, now fixed.

## The mechanism

- Non-`own` allocations bump into the current `RtScope` arena;
  reclamation happens only at `rt_scope_leave` → `join_scope`
  (rt.c) — which frees arena + scope-tracked heap.
- **Plain calls emit no `rt_scope_enter`** — confirmed in emitted
  C: `a->a_sc` scope wrapping exists only on the susp-arg path
  (codegen.oxl:3835/3947 + 3860/4030), not ordinary call sites.
  Every non-own temporary inside a callee accumulates in the
  *caller's* arena until fn return.
- `scope {}` is a real AST stmt (`Node.Scope`) lowering to
  `{ RtScope _scN; rt_scope_enter(&_scN); <body>
  rt_scope_leave(&_scN); }` in plain ctx (codegen.oxl:4664-4671)
  and `rt_scope_enter(&fr->scN)` in frame ctx (5443) — frames
  carry dedicated scope slots.
- `own` allocations are untracked mallocs — unaffected by any
  scope boundary (that class is closed by #374 + manual frees).

## Why implicit scoping is a semantics fork (not a bug fix)

Wrapping loop iterations in enter/leave frees arena values that
**escape** — assigned to outer vars, appended to outer slices,
returned, captured. The C lane's model permits arena values to
outlive their producing statement freely (fn return is the only
guaranteed boundary). Implicit per-iteration scoping is only safe
where no arena value escapes the iteration → needs a conservative
escape analysis that fails closed, or explicit user opt-in.

## Surface for the decision

- Analysis point: `lstmt`/`gstmt` for-loop lowering — same place
  `Node.Scope` wraps today; the wrap could be emitted around loop
  bodies conditioned on escape-safety.
- Escape surface in oxl: assignments to non-body-local names,
  `push`/`append` into outer slices, map stores, returns, closures
  (`k_clos` captures), susp parks (frame ctx), `go`/`spawn` args.
- Corpus: every `tests/*.oxl` loop is a witness for/against; the
  oracle differential vs C lane already exists per-lane.
- Related: the `fmt --check` OOM (#363, fixed differently —
  per-file `scope {}` wrap in the driver) proves the idiom works
  at the tool level too.

## Open questions for brainstorm

- Fail-closed escape analysis in lower/codegen (option B on the
  issue) vs documented opt-in (option A) vs per-statement temp
  scoping (C) vs defer to allocator rework (D).
- If B: does the analysis live in `check` (types known) or
  codegen (control flow known)? Note the same question would face
  the LLVM and native lanes — three lowering sites.
- Whether `for` bodies inside susp fns need frame-scope slots
  (`fr->scN`) — they do per 5443, which bounds the susp case too.

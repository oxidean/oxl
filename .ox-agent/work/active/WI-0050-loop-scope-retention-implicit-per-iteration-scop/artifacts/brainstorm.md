# WI-0050 brainstorm — implicit per-iteration scoping (issue #373)

Discovery: `artifacts/discovery.md`. This is a **semantics fork**:
implicit scoping changes when arena memory frees — observable
behavior. Decision is human-gated; this stage produces the
decision-ready options.

## The fork

Arena values may legally outlive the statement that produced them
(fn return is the only guaranteed boundary today). Implicitly
scoping loop iterations frees anything that escapes — a miscompile
class, not a QoL toggle.

- **A. Opt-in `scope {}`, documented** — the idiom exists; the
  driver itself uses it (`fmt` per-file wrap, #363). Zero risk;
  only helps users who know it. The reported hmac loop is fixed by
  a one-line wrap *today* — education gap, not capability gap.
- **B. Implicit per-iteration scoping behind escape analysis** —
  emit `rt_scope_enter`/`leave` around loop bodies where the
  lowering proves no arena value escapes (no aggregate writes to
  outer vars, no push/append into outer slices, no map stores, no
  returns of arena values, no closure captures of arena values, no
  susp parks). Fails closed → today's behavior. Covers the
  reported daemon-loop shape automatically.
- **C. Per-statement temp scoping** — same escape problem in
  miniature, smaller win. Superset of B's analysis for less gain.
- **D. Defer to allocator rework** — pushes a user-facing OOM onto
  an unscheduled redesign.

## Where B's analysis could live

- **`check` (types visible)** — knows which exprs produce arena vs
  `own` values (type-driven), but control-flow escape needs
  dataflow it doesn't currently compute.
- **codegen (CFG visible)** — sees the loop body as a unit; but
  arena-vs-own distinction is type knowledge it would have to
  re-derive. The escape set is per-name, though — codegen's
  env/name resolution is the natural place to ask "does this name
  outlive the block".
- **Both lanes, three times** — C/LLVM/native each need the wrap
  (or shared `check`-computed annotation). Native lane's
  `Node.Scope` handling already exists (`lpush`/`scope` block);
  LLVM mirrors C's emit pattern.

## Recommendation offered to the decision

**B + A**: implicit scoping with a conservative fail-closed
escape analysis (first landing may accept only loops with *zero*
outer-name aggregate writes — measurable coverage first, breadth
later), plus documenting `scope {}` as the manual control. If B's
first-cut coverage proves too thin, A still stands.

## Disagreements kept

- The "correct" fix per memory-model purists is scoped-allocation
  semantics in the language (lexically bound arenas) — a much
  bigger change than this WI; noted as the long-term direction,
  not the deliverable here.
- B risks teaching users the compiler "just handles" memory —
  then surprising them in the bailout case. The diag surface
  matters: a `note:` when a loop isn't scoped because escape
  wasn't provable could be noise; decide whether silent or noted.

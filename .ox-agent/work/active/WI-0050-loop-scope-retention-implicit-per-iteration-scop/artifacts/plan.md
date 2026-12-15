# WI-0050 plan — implicit per-iteration scoping

Spec: `artifacts/spec.md`. Decision: ADR-0035 + amendment (IN-0023,
verdict placement, call-arg contract). Closes issue #373's
scope-retention half (#374 shipped the own-alloc half).

Conventions carried: stage = one commit set; every stage ends
with focused tests green + `stage0` emit fixpoint +
`git diff --check` clean. The verdict is fail-closed — any stage
may only *add* boundaries; a bail must emit byte-identical code
to today.

## P50.1 — checker escape verdict (no emission change)

**Goal**: `Node.For` carries a verdict the lanes can read;
analysis lands with zero emitted-code delta.

1. **`may_hold_arena(ty)` predicate** in `bootstrap/check` —
   recursive: positive on `str`/`[]T`/`map`/`iface`/`fn`/`shared`/
   reflect-handle types and any aggregate transitively containing
   them; negative on scalars, `own T`, `ref`/`mut` borrows of own,
   raw ptrs, `chan`/`scope` handles.
2. **Body walk** per `Node.For` — reuse `env.scopes[sc].gen` name
   resolution + `borr_*`/`alias_*` machinery (`node_alias_binds`
   :2560, `expr_borrows` :2701). Bail triggers per spec §Contracts
   (outer arena-capable aggregate writes, arena-carrying exits,
   defer/spawn/go/select, captures, susp parks, unclassified).
3. **Verdict carrier** — amended at P50.1 implementation: enum
   payloads are immutable post-construction (probed — `.sc =` on a
   bound variant errors), so `Node.For` cannot carry the flag.
   Landed instead: `parser.NList` gains `lsc: int`; the `for` body
   is always a `Node.List{items}` whose head cons is a mutable
   struct — match-bound `own` fields write through (probed). Only
   `1` is ever stored (wrap); nil/empty bodies and bail/no-alloc
   all read as 0 — fail-closed, zero-copy, no lookup plumbing.
4. **Coverage instrumentation** — `--dump-loop-scopes` debug flag
   prints per-loop verdicts (file:line → verdict + bail reason);
   run over tests/fixtures + std/ + bootstrap/ to produce the
   coverage table (data for the spec's acceptance #5).
5. Gate: suite green with verdict computed-but-unread (dead
   field); fixpoint byte-identical — this stage MUST NOT change
   emission.

## P50.2 — C lane emission (plain ctx) + kill-switch

**Goal**: safe loops get the boundary in the C lane; retention
fixed for the common plain-fn case.

1. `Node.For` lowering in `codegen.oxl` reads the verdict:
   wrap → `{ RtScope _scN; rt_scope_enter(&_scN); <body>;
   rt_scope_leave(&_scN); }` per iteration (codegen.oxl:4664
   shape); skip → today's emission verbatim.
2. **Edge exits**: `ret`/`Node.Break`/`Node.Continue` inside a
   wrapped body emit `rt_scope_leave(&_scN)` before the jump —
   the analysis already proved no arena value rides the exit.
   `gdefers` unchanged (defer marks are fn-scoped).
3. **Header placement**: condition/step/range expressions stay
   outside the boundary; header decls count as outer names.
4. **`--no-implicit-scope` flag** (driver option): forces verdict
   0 everywhere — kill-switch per spec.
5. Gate: hmac-style repro fixture — RSS ceiling vs explicit
   `scope {}` baseline (≤ ~390MB on the 300k-iter shape, vs 1360MB
   unscoped); bail fixtures byte-identical emitted C vs baseline;
   suite + fixpoint green.

## P50.3 — frame-ctx C lane + LLVM + native lanes

**Goal**: verdict consumed by every emitting lane; parity across
lanes on loop fixtures.

1. C lane frame ctx: susp fns' safe loops emit
   `rt_scope_enter(&fr->scN)` (codegen.oxl:5443 shape — dedicated
   frame scope slot); bodies containing parks bail in P50.1 so
   this only ever wraps non-parking bodies.
2. LLVM lane: llvm.oxl:3300/5975 sites mirror the C shapes.
3. Native lane: `native/lower.oxl:3492/3717` — loop-body wrap via
   the LIR `rt_scope_enter`/`rt_scope_leave` call ops; native
   already knows how to call rt_* (defer work precedent).
4. Gate: cross-lane parity on loop fixtures (C ↔ native ↔ llvm
   output compare); susp-frame fixtures (WI-0049's iface_susp*)
   stay byte-parity — bail keeps them untouched.

## P50.4 — retention gate, coverage report, docs, closeout

**Goal**: durable proof + user-facing docs; WI readied for ship.

1. Suite retention fixture: bounded-RSS loop test (hmac-shaped or
   dedicated) with an RSS ceiling assert in tests/run.sh — the
   regression net for #373's class.
2. Coverage table committed as an artifact: per-corpus-loop
   verdict counts (wrapped / bailed-by-reason / skipped-no-alloc)
   from the P50.1 flag across tests/fixtures + std + bootstrap.
3. Docs (`docs/` memory-model + `scope {}` reference): implicit
   scoping as default semantics; bail rules; the call-arg
   contract; the kill-switch; explicit `scope {}` still wins.
4. ox-agent closeout: WI → verify → ship gate; index.json +
   events committed on the impl PR; #373 closed with the
   measurement table.

## Dependency / risk notes

- P50.1 before P50.2: lanes read a verdict — landing emit first
  would default-wrap nothing (fail-closed) but leaves the flag
  unread; keep order.
- Shared files with WI-0049's tail (`lower.oxl` susp paths) —
  sequence implementation start after #390 merges; both touch
  lower/check — rebase, not parallel churn.
- Self-host: the driver's own loops get wrapped at stage0+ —
  fixpoint is the blast-radius gate (spec §Risks).
- `rt_scope_enter` per-iteration cost (xmalloc + sync init) is
  the perf risk — lazy-arena init is documented as the WI-0052
  mitigation if WI-0051 corpus shows regression; not a blocker.

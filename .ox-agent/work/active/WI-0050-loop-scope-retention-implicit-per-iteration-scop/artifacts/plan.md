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
   struct — match-bound `own` fields write through (probed). The
   exact verdict is stored (`1` wrap, `2` no-alloc); bail and
   nil/empty bodies read as 0 — fail-closed, zero-copy, no lookup
   plumbing. Only `1` activates lane emission.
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
   wrap → `{ RtScope _scN; rt_scope_enter_iter(&_scN); <body>;
   rt_scope_leave(&_scN); }` per iteration (codegen.oxl:4664
   shape); skip → today's emission verbatim.
2. **Edge exits**: `ret`/`Node.Break`/`Node.Continue` inside a
   wrapped body emit `rt_scope_leave(&_scN)` before the jump —
   the analysis already proved no arena value rides the exit.
   `gdefers` unchanged (defer marks are fn-scoped).
3. **Header placement**: condition/step/range expressions stay
   outside the boundary; header decls count as outer names.
4. **Kill-switch** — landed as env `OXL_NO_IMPLICIT_SCOPE` (spec's
   "or equivalent"), read once per `emit()` into `g.noisc`; forces
   bail emission corpus-wide. The `--no-implicit-scope` driver flag
   remains planned (needs plumbing through cmd/oxl -> emit()).
5. Gate: hmac-style repro fixture — RSS ceiling vs explicit
   `scope {}` baseline (≤ ~390MB on the 300k-iter shape, vs 1360MB
   unscoped); bail fixtures byte-identical emitted C vs baseline;
   suite + fixpoint green.

**P50.2 landed notes (implementation-time amendments)**

- Emission: plain-ctx `Node.For` wraps on `body`'s `NList.lsc == 1`:
  `{ RtScope _scN; rt_scope_enter_iter(&_scN); <body>;
  rt_scope_leave(&_scN); }`. `g.iscp` tracks open implicit scope
  ids; `Ret` first redirects the allocation cursor (not the lexical
  `tls_scope` cleanup chain) through `rt_scope_alloc_redirect` to the
  parent of the outermost scope the drain closes. Scope teardown is
  split: children of all open ids join innermost-first before
  `gdefers` runs, then return operands evaluate while their backing
  is still live, and only then are the scopes finished innermost-first
  — defer and operand allocations land in the surviving scope, neither
  dies with the iteration arena, and explicit-scope children finish
  before enclosing defers.
  `Break`/`Continue` leave the top only.
- Escape-walk refinement found by the first self-host gate (the
  snapshot compiler segfaulted at 237 wrapped loops): the original
  walk only covered `Assign` targets — calls mutating outer storage
  through `mut`/`own` args and receivers (`env_push(g.env)`,
  `arr.push(x)`, `map_set(m,k,v)`) escaped unchecked. The walk now
  covers every expression: call args + method receivers bail on
  `own`/`mut` handles to arena-capable storage (plain immutable
  reads are safe — `expected mut T` proves a plain value can never
  reach a `mut` param), and a source-ordered alias prepass marks
  locals bound from `own`/`mut` sources (`let e = g.env`,
  `[a,b] = f(outer)`, match binds over a `mut` subject) so writes
  and calls through them bail too.
- Fixtures: `callbail.oxl` (mut-arg call), `alias.oxl` (mut-borrow
  alias), `readcall.oxl` (immutable outer read still wraps).

- Fixtures: `callbail.oxl` (mut-arg call), `alias.oxl` (mut-borrow
  alias), `readcall.oxl` (immutable outer read still wraps),
  `viewalias.oxl` (`let s = xs[lo:]` view-write bails),
  `retcall.oxl` (`return len(s)` wraps — scalar-call ret).
- Two more escape classes found by the self-host gate
  (tests__native_lir_test trapped on a false wrap): (a) call args
  and method receivers whose *arg type* is a write-through
  container (`lscope_container_ty`: slice/struct/enum/own/mut/ref/
  chan/shared/iface/fn/err/var/unk) rooted outside the loop bail —
  `mark_use(ps, ...)` writes `ps[i]`'s elements through a non-`mut`
  slice param. The spec's call-arg contract bounds the rule: data
  args (scalars, `str`, bound-locals, unrooted temporaries like
  `"x"+itoa(i)`) are assumed non-retained and stay safe;
  `lscope_pure_builtin` skips the check for known non-retaining
  builtins (`println`, `itoa`, `len`, ...); `lscope_arg_ty`
  resolves arg value types so `xs[i]` classifies as its element;
  (b) re-slice/field views share outer backing
  (`let s = xs[lo:]`), and aggregate literals/variant ctors embed
  outer refs — the alias prepass walks init expressions recursively
  (`lscope_alias_hit`).
- Nested-loop edge exits: `g.iloop`/`lx.iloops` per-for markers —
  a `break`/`continue` in an unwrapped inner loop nested inside a
  wrapped outer must not leave the outer scope (premature leave
  double-finishes at the iteration tail). Frame/LLVM lanes get this
  for free via the GLab `d` depth.
- Post-review hardening: direct `as`-payload and value-match call
  args now keep outer backing visible to the provenance walk
  (`lscope_taint_root` + the existing match provenance walk); the
  verdict carrier records the exact verdict (`2` for no-alloc) even
  though only `1` activates lane emission. Nested value matches under
  `as`/index/slice/field/literal wrappers in call args get the same
  provenance walk as bare matches, and `as`-wrapped assignment
  targets continue into their embedded index/slice expressions.
  Native dead `break`/`continue` blocks no longer materialize orphan
  LIR blocks just to drain scopes. Runtime coverage gained nested
  wrapped/unwrapped edge-exit parity plus the susp-frame fixture in
  the native lane gate.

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

**P50.3 landed notes**

- C frame ctx: `Node.For` wraps as a dedicated frame scope —
  `rt_scope_enter(&fr->scN)` at the loop head after the cond
  branch, `gfscope_close` (join_poll suspend + finish + propagate)
  at the tail. Pushed onto `g.sopen` so `Ret` (`gfscope_drain 0`)
  and `Break`/`Continue` (loop-entry depth `d`) close it for free.
- LLVM lane: same shape — plain ctx alloca `%scN` + enter/leave
  (`lscope_alloc` + `lcallrtv`), frame ctx `lfscope_addr` +
  `lfscope_close`; `g.sopen` + `lscope_drain`/`lfscope_drain` cover
  all edge exits.
- Native lane: susp fns reuse `lscope_open`/`lscope_close` frame
  slots (the `lsd` depth marker already routes drains); plain fns
  gain `lisl_*` — `lnewslot(rt_scope_max())` + `rt_scope_enter` /
  `rt_scope_leave` call ops, `islots` drain-all on `Ret`, `iloops`
  per-for markers for `Break`/`Continue`.
- Env kill-switch is honored in all three lanes
  (`g.noisc`/`lx.noisc` read `OXL_NO_IMPLICIT_SCOPE` once per
  emit/lower).
- Verified on `framesusp.oxl` (susp iface fn + alloc loop): C
  emits enter/join_poll/finish; `lir`/`lir-alloc` emit the call
  ops; `llvm` emits alloca + enter + join_poll + finish. Bail
  fixtures unchanged in every lane.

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

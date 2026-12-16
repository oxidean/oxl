# WI-0052 plan — optimization pass vs go/rust

Spec: `artifacts/spec.md`. Decisions: ADR-0037 (strcat),
ADR-0036 (methodology), ADR-0035 (memory model — consumed).
Baseline: WI-0051 `artifacts/baseline.md`. Bar: geomean ≥ go,
floor 0.8× go/bench, stretch ≥ rust.

Conventions: each stage lands with a before/after
`bench/results/*.json` — measure-or-don't-touch. Suite + fixpoint
green per stage. Sequencing note: P52.1/52.2 can start
immediately; P52.3+ sequence after #390 merges (shared susp
machinery) and interleave with WI-0050 (retention compounds).

## P52.1 — `rt_strcat` amortization (ADR-0037)

**Goal**: concat/lines quadratic → amortized; retention O(n²) →
~2× final size.

1. Side-table: global `ptr → {cap, scope*}` open-addressed map
   (or scope-chained registry — implementer's call at the binding
   constraint); entries registered when strcat allocates with
   headroom.
2. `rt_strcat` fast path: hit + `a.n + b.n <= cap` → memcpy at
   `a.p + a.n`, return `{a.p, a.n + b.n}`.
3. **Scope-lifetime binding**: buffers registered to their owning
   scope; `join_scope` clears the scope's entries (fail-closed:
   unowned → skip in-place path).
4. Tests: aliasing fixture (`b = s; s += x; assert b unchanged`),
   recycled-scope fixture (tight scope loop — stale-entry alias
   attempt), concat/lines parity.
5. Gate: concat+lines ≤ go's numbers or 0.8× floor min; RSS
   < 4× final size; suite green.

## P52.2 — own-alloc destructor audit

**Goal**: the by-convention own-leak class stops (driver/stdlib).

1. Audit pass over `own` values whose destructors never run —
   driver emission path (~10M allocs/emit class) + stdlib.
2. Fix via `RtSlice.base` machinery (shipped #374) + explicit
   frees where provable.
3. Gate: alloc counters on `oxl build` self-emit drop measurably;
   no functional change.

## P52.3 — native codegen quality (profile-first)

**Goal**: `loops` native ≥ oxl-C; `fib` native ≤ go.

1. **Diagnosis artifact FIRST** — disasm both lanes' hot loop for
   `loops` + `fib`; op-count + bounds-check + spill comparison
   committed as a stage artifact.
2. Fixes by evidence: bounds-check elision where provable,
   induction-var strength reduction, spill reduction, `itof`
   hoisting.
3. Gate: loops native ≥ oxl-C measured; fib native ≤ go measured.

## P52.4 — scheduler round-trip

**Goal**: chanping ≥ 4× over baseline 891ms.

1. **Profile first**: strace/perf the park→wake→steal path —
   wakeup latency vs lock scope vs steal order.
2. Fix dominant cost: spin-poll window / wake batching / mutex
   narrowing.
3. Gate: measured ≥4×; susp fixtures stay parity-green
   (shared machinery with WI-0049 — starts after #390 merges).

## P52.5 — `std/collections.Map`

**Goal**: mapops ≤ ~1.5× go.

1. Profile set/get/del split first; then hash function (wyhash/
   FNV-1a-64), growth policy, per-op alloc count.
2. Gate: ≤1.5× go measured.

## P52.6 — re-baseline + floors as CI gate

**Goal**: the program's scoreboard + durable gate.

1. Full corpus re-run → `artifacts/baseline-v2.md` committed
   (both tables side by side, deltas marked).
2. Geomean over all-four-ok lanes + per-bench floors written into
   the `bench` CI job as real thresholds (report-only → gate).
3. Floors = achieved − variance margin (runner variance measured
   across the CI-leg history by then).
4. Gate: acceptance table in spec §Acceptance fully measured.

## Dependency / risk notes

- P52.1/52.2 unblocked now; P52.4 after #390 (susp machinery);
  WI-0050 lands independently and its re-baseline contribution
  shows up in P52.6's table.
- The side-table is the only correctness-critical item — its
  fail-closed rule + alias/recycle fixtures are the net.
- If a stage's measurement can't show improvement, the stage
  doesn't land — no landed-but-unproven optimizations.

---
covers:
  - runtime/**
  - bootstrap/codegen/**
  - std/collections/**
  - bench/**
  - tests/**
  - .github/workflows/ci.yml
---
# Spec — runtime + codegen optimization to match/beat go and rust (WI-0052)

Status: draft for review
Upstream: discovery.md, brainstorm.md (this WI), ADR-0037
(rt_strcat shape), ADR-0036 (methodology), ADR-0035 (WI-0050 —
consumed not duplicated). Baseline: WI-0051 `artifacts/baseline.md`.
Tracker: #386. Perf bar: geomean ≥ 1.0× go, floor ≥ 0.8× go
per bench, stretch ≥ rust.

## Problem

The committed baseline shows four real gaps and one regression —
this WI closes them in gap order, measuring each fix against the
harness rather than guessing:

| gap | oxl | go | rust | verdict |
|---|---|---|---|---|
| lines | 2611ms / 6.2GB | 2.43ms | 0.94ms | retention + strcat quadratic |
| concat | 870ms / 2.0GB | 192ms | 0.72ms | strcat quadratic |
| chanping | 891ms | 4.8ms | 768ms | scheduler round-trip |
| mapops | 96–108ms | 39ms | 49ms | hash/buckets ~2.5× |
| fib | 11.9 (nat) | 8.5 | 4.3 | call overhead |
| loops | 7.5 (nat) vs 1.45 (oxl-c) | 2.34 | 1.54 | native *regresses* vs C lane |

## Scope

### In

- **`rt_strcat` amortization (ADR-0037)** — ptr→cap side-table,
  scope-lifetime-bound entries, alias-safe in-place append; the
  sqlite_query scratch pattern (rt.c:4956) is the shape reference.
  Extends to `push`-class slice amortization if the mechanism
  generalizes cleanly.
- **Native codegen quality (profile-first)** — the `loops`
  regression (native 5× slower than oxl-C on pure ALU) and `fib`
  call overhead get a measured diagnosis before any change:
  bounds-check emission, induction-var handling, spill pressure,
  `itof`/cvt costs. Fixes by evidence.
- **Scheduler round-trip** — chanping ~45µs/rendezvous vs go
  ~0.24µs: profile the park→wake→steal path (strace/perf), fix
  the dominant cost (wakeup batching, spin window, mutex scope).
  Shared surface with WI-0049's susp machinery — sequence after
  #390 merges.
- **`std/collections.Map`** — hash function + growth policy +
  per-op allocation; target under ~1.5× go on mapops.
- **Own-alloc destructor audit** — driver/stdlib `own` leaks by
  convention (the ~10M-allocs-per-emit class); the `RtSlice.base`
  machinery from #374 is the fix substrate.
- **Re-baseline + floors** — post-fix corpus run committed;
  per-bench floors set against achieved numbers + observed CI
  variance, encoded as the `bench` job's first real gate.

### Out

- WI-0050's implicit scoping itself (separate WI — consumed here
  as a re-baseline input).
- arm64-specific tuning (WI-0046's axis owns platform coverage;
  this WI is x86_64-first with port notes).
- Language-level semantic changes, GC experiments, ABI changes.
- Fib/loops *beating* rust — stretch only; the floor is go.

## Contracts

- **Measure-or-don't-touch (binding)** — every fix stage lands
  with a before/after `bench/results/*.json`; a stage that can't
  show the number doesn't land.
- **No correctness borrowing (binding)** — optimizations never
  change observable semantics; `rt_strcat` aliasing stays
  observably identical (ADR-0037's invariant); the suite +
  byte-parity gates are the enforcement.
- **Scope-lifetime binding for the side-table (binding)** —
  ADR-0037's constraint: entries die with their scope; unowned
  registration falls back to the copy path. Never a stale-entry
  alias.
- **Floors from data (binding)** — the CI gate's thresholds are
  set against the post-fix table + observed runner variance, not
  the target values.
- **Skip honesty (binding)** — benches that can't run on a lane
  keep reporting `skip`+reason; a geomean computed over subsets
  states its denominator.

## Acceptance criteria

1. `concat` + `lines`: both under go's numbers or within 0.8×
   floor minimum, AND peak RSS < 4× final size (vs 2GB/6.2GB).
2. `mapops` ≤ ~1.5× go.
3. `chanping` ≥ 4× improvement over baseline 891ms (go parity is
   the stretch, not the floor).
4. `loops` native ≥ oxl-C (regression closed); `fib` native ≤ go.
5. Corpus geomean ≥ 1.0× go computed over lanes where all four
   run; floor ≥ 0.8× go per bench.
6. Re-baselined `artifacts/baseline-v2.md` committed; CI `bench`
   job encodes floors as a real gate (was report-only).
7. `tests/run.sh` all green; stage0 fixpoint byte-identical;
   byte-parity fixtures unchanged.

## Risks

- **Side-table scope binding** — the one correctness-critical
  piece of ADR-0037; mitigated by fail-closed fallback + a
  dedicated aliasing/recycled-ptr test fixture.
- **Profile-first discipline** — the loops regression has ≥4
  plausible causes; the plan stages force the diagnosis artifact
  (disasm comparison) before code changes.
- **WI-0049/50 coupling** — scheduler work shares susp machinery;
  strcat compounds with implicit scoping. Sequenced: #390 merge →
  WI-0050 → this WI's scheduler stage can start once both land.
- **Benchmark gaming temptation** — floors are set post-fix
  against real numbers; moving a floor later requires the same
  evidence bar.

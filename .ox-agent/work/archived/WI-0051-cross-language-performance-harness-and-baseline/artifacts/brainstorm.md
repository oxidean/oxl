# WI-0051 brainstorm — cross-language perf harness

Discovery: `artifacts/discovery.md` (anchors + corpus + acceptance).
This stage resolves the methodology forks before the spec fixes
them — the harness's credibility is the product; a bench that
reads 20% wrong silently drives WI-0052 tuning off a cliff.

## Fork 1 — timing methodology

- **A. Median-of-N wall clock** (subprocess `time.monotonic`,
  N≥5, drop first as warmup) — robust to scheduler noise;
  under-reports best-case. Cheap, honest.
- **B. Min-of-N** — closer to true work under contention, but a
  fast outlier can hide a real regression; pair with median.
- **C. `perf stat` cycles/instructions** — denoises wall noise,
  Linux-only, and overkill for a cross-language gate.
- **D. `hyperfine`-style statistical runs** — the tool isn't
  installed; replicating its CLR/robust-mean in the driver is
  reinventing for elegance.
- **Recommended: A + report min alongside.** Median is the gate
  number; min is printed for drift detection. RSS via
  `resource.getrusage(RUSAGE_CHILDREN).ru_maxrss` — caveat: it is
  a running MAX over all children, so each measured child must run
  in its own `os.wait4`/`subprocess` boundary and the driver reads
  per-child rusage (wait4 gives per-call rusage — use it, not the
  aggregate).

## Fork 2 — build-time fairness

- **A. Cold-cache only** (`go build` with GOCACHE cleared, rustc
  fresh target dir, oxl fresh) — the honest "first build" number
  users feel; slow to run ×N.
- **B. Warm-cache** — the dev-loop number users actually pay
  daily; but caches hide real work differently per toolchain
  (go's is excellent).
- **C. Both, reported separately.** Cold×1 + warm median-of-N.
  Slightly more runtime, no ambiguity.
- **Recommended: C.** Dev-loop performance is the WI-0053 target;
  cold is the correctness-of-claims anchor. Report both, gate on
  neither yet (report-only CI).

## Fork 3 — correctness gate

- **A. Byte-equal stdout** across oxl-C/oxl-native/go/rust before
  any timing counts — a wrong fast answer doesn't count.
- **B. Checksum/exit-code only** — faster, weaker.
- **Recommended: A.** Programs are spec'd to produce identical
  output; the diff is also a smoke test for lane parity bugs.

## Fork 4 — corpus breadth vs runtime

- **A. Full discovery list** (fib/loops/matmul/slicechurn/mapops/
  tree/concat/splitjoin/fmt/lines/json/chanping/spawnscale/hello)
  — ~14 benches × 4 binaries × N reps; runs minutes.
- **B. Core-8** for CI (fib, loops, slicechurn, mapops, concat,
  lines, chanping, hello) + extended list opt-in — keeps the
  report-only leg cheap enough to leave on.
- **Recommended: B** — CI leg runs core-8; `bench/run.py --all`
  runs everything locally.

## Fork 5 — CI integration

- **A. Report-only job** (`edited`-gated like the heavy legs),
  uploads `bench/results/*.json` + renders the table in step
  summary — no threshold until WI-0052 defines floors.
- **B. Immediate threshold gate** — premature: no baseline yet,
  runner variance unknown.
- **C. Nightly/scheduled only** — hides it from PR view where
  perf regressions get authored.
- **Recommended: A**, mirroring the edited-bridge pattern —
  visible on demand, blocks nothing.

## Disagreements kept

- Statistical rigor (Mann-Whitney / noise floors) was argued —
  parked: a median-of-5 over deterministic micro-benches has been
  enough to trust ~±10% locally; WI-0052 raises floors once real
  variance data exists. Recording rather than deciding now.
- Pinning CPU affinity (`taskset`) reduces variance but
  complicates the runner matrix (macOS lacks it) — dropped for
  v1; document variance instead.

# ADR-0036: perf-harness methodology — median-of-N + min, cold+warm build times, byte-equal correctness gate, report-only CI

Status: accepted (WI-0051, feeds WI-0052/WI-0053) — 2026-12-15

## Decision

The `bench/` harness measures with a fixed, documented
methodology rather than tool-convention defaults:

- **Runtime**: median of N≥5 timed subprocess runs (first dropped
  as warmup), reported alongside min. Per-binary peak RSS comes
  from per-child `wait4` rusage — `RUSAGE_CHILDREN.ru_maxrss` is a
  running MAX over every child and silently conflates binaries.
- **Build time**: cold (fresh caches/target dirs) and warm
  (dev-loop) both measured and reported separately — go's warm
  cache hides real work; reporting only warm flatters go, only
  cold flatters nobody.
- **Correctness gate**: byte-equal stdout across oxl-C,
  oxl-native, go, rust before any number counts. A wrong fast
  answer doesn't count — the diff doubles as a lane-parity smoke
  test.
- **CI**: report-only `bench` job, `edited`-gated like the heavy
  legs, uploading `bench/results/*.json` + a rendered table.
  No threshold gate until WI-0052 defines floors against real
  runner variance.
- **Corpus**: core-8 in CI (fib, loops, slicechurn, mapops,
  concat, lines, chanping, hello); the full discovery list via
  `bench/run.py --all` locally.

## Consequences

- Every number in `artifacts/baseline.md` and the docs perf page
  carries the methodology with it — median-of-5, warmup-dropped,
  per-child RSS — so later claims stay auditable.
- Runner variance stays unmeasured until the CI leg produces real
  data; WI-0052's geomean floor (0.8× go) and stretch (≥ rust) get
  set against that, not guessed now.
- taskset/affinity pinning and inferential statistics were
  considered and dropped for v1 — recorded in brainstorm.md's
  disagreements; revisiting needs variance data, not intuition.

# WI-0051 — Discovery: cross-language perf harness + baseline vs go/rust

## Goal

A repeatable benchmark suite that compiles the same programs in oxl, go, and
rust, times them, and reports a table — the measurement spine for WI-0052
(optimization) and the regression gate that keeps perf honest in CI.

## Measured anchors (2026-12-15, WSL x86_64, go1.26.5, rustc nightly-1.100, gcc 16)

Single trivial `fib(32)` program — indicative only, not a baseline:

| metric | oxl (C lane) | oxl (native) | go | rust |
|---|---|---|---|---|
| build | ~920ms | **~40ms** | ~260ms | ~250ms |
| run | ~14ms | ~12ms | ~8ms | ~5ms |

- Native lane already beats `go build` ~6× on hello-scale — the build-time
  story is structural (no `cc` invocation), not incremental.
- Runtime is the same ballpark on pure call overhead; the corpus must cover
  allocation, strings, maps, IO, and concurrency to find real gaps.

## Corpus design (`bench/corpus/<name>.{oxl,go,rs}`)

Keep programs small, deterministic, identical algorithm across languages:

- **compute**: `fib` (call overhead), `loops` (nbody-ish FP/int mix), `matmul`
- **alloc**: `slicechurn` (push/regrow), `mapops` (insert/lookup/delete), `tree` (node alloc)
- **string**: `concat` (the known `rt_strcat` quadratic class), `splitjoin`, `fmt`
- **io**: `lines` (read+split+count), `json`-ish parse if std has it
- **concurrency**: `chanping` (rendezvous, exists as tests/conc_ping.oxl),
  `spawnscale` — C lane only until WI-0049 P9.3 lands
- **startup**: `hello` (binary size + startup+exit latency)

## Harness (`bench/run.py` + `bench/run.sh`)

- No hyperfine on this host — python driver: subprocess timing (median + min of
  N≥5), `resource.getrusage(RUSAGE_CHILDREN).ru_maxrss` for peak RSS, binary
  size, build time. Emits `bench/results/<ts>.json` + a markdown table.
- oxl runs both lanes where possible: `--target c` and `--target native`
  (native skips susp-dependent benchmarks until P9.3).
- go: `go build` default (its release posture); rust: `rustc -O`.
- Verifies output equality across the three binaries before timing — a wrong
  fast answer doesn't count.

## Acceptance

- `bench/run.sh` produces the comparison table end-to-end, one command.
- Baseline report committed as `artifacts/baseline.md` (feeds WI-0052).
- CI job `bench` (report-only, `edited`-gated like the heavy legs) uploads the
  table; no threshold gate until WI-0052 defines floors.
- docs: new `docs/site` performance page carrying the baseline table
  (manifest validate must pass).

## Dependencies / non-goals

- Blocks: WI-0052 (needs baseline), feeds WI-0053 (build-time numbers).
- Not a tuning pass — measurement infrastructure + honest baseline only.

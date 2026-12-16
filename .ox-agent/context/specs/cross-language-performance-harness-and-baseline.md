---
covers:
  - bench/**
  - .github/workflows/ci.yml
  - docs/**
  - tests/**
---
# Spec — cross-language performance harness + baseline (WI-0051)

Status: draft for review
Upstream: discovery.md, brainstorm.md (this WI), ADR-0036
(methodology), #386 (perf-program tracker). Feeds WI-0052
(optimization floors) and WI-0053 (build-time default).

## Problem

The perf program (#386) has measured anchors but no repeatable
instrument — every number quoted so far is a one-shot manual run.
WI-0052 cannot tune against a target it cannot re-measure, and
CI cannot keep perf honest without a report. This WI delivers the
harness and the first committed baseline. It ships *measurement
infrastructure*, not tuning.

## Scope

### In

- **`bench/corpus/<name>.{oxl,go,rs}`** — one algorithm per name,
  three sources. Core-8 (CI set): `fib`, `loops`, `slicechurn`,
  `mapops`, `concat`, `lines`, `chanping`, `hello`. Extended
  (`--all`): `matmul`, `tree`, `splitjoin`, `fmt`, `json` (if std
  coverage exists at impl time — else drop loudly), `spawnscale`
  (C lane only until WI-0049's susp work is ubiquitous).
- **`bench/run.py`** — stdlib-only python driver:
  - builds each program in each lane present (`--target c` +
    `--target native`; native skips susp-dependent benches until
    the carve list allows), `go build`, `rustc -O`
  - verifies byte-equal stdout across all four binaries before
    timing (a wrong fast answer fails the bench, loudly)
  - times: median of N≥5 runs (first dropped as warmup) + min;
    per-binary peak RSS via per-child `wait4` rusage; binary size
  - build time: cold (fresh caches/target) + warm, reported
    separately
  - emits `bench/results/<ts>.json` (machine record) + prints a
    markdown table (human record)
- **`bench/run.sh`** — one-command entry: toolchain checks,
  corpus build, run, table.
- **CI leg** `.github/workflows/ci.yml` — `bench` job,
  `edited`-gated like the heavy legs (same dispatch pattern),
  runs core-8, uploads `bench/results/*.json` artifact, renders
  the table into the step summary. No thresholds — report-only
  per ADR-0036.
- **`artifacts/baseline.md`** — the committed first table on the
  dev host (WSL x86_64) with the methodology preamble; WI-0052's
  floors are set against this + CI-leg variance.
- **Docs** — `docs/` performance page carrying the baseline table
  + methodology; manifest validation must pass.

### Out

- Any optimization of oxl itself (WI-0052 owns that).
- Threshold gates / regression blocking — floors land with
  WI-0052 once runner variance is measured.
- Statistical machinery beyond median/min (recorded disagreement,
  ADR-0036).
- arm64/macOS corpus runs — the harness is portable but the
  baseline is x86_64-linux; WI-0046's axis adds platforms later.

## Contracts

- **Methodology is binding** — every reported number carries
  ADR-0036's definitions: median-of-5 warmup-dropped, min
  alongside, per-child RSS, cold+warm build split, byte-equal
  correctness gate.
- **Corpus discipline** — same algorithm, same output across the
  three languages; micro-benches sized to ~10ms–2s runtime each
  (timing noise floor) — a bench that runs under ~5ms gets its
  workload scaled up, not its precision argued.
- **Lane honesty** — oxl runs BOTH lanes where the carve list
  allows; a bench that can't build on a lane reports `skip` with
  the carve reason, never a fabricated number.
- **Results are data** — `bench/results/*.json` is the machine
  record (schema: per-bench {build_cold_ms, build_warm_ms,
  run_median_ms, run_min_ms, rss_kb, size_bytes, status} × lane),
  the markdown table is derived, never authored.
- **Non-blocking CI** — the `bench` job never gates a merge; its
  failures (toolchain missing, bench crash) are visible but
  advisory.

## Acceptance criteria

1. `bench/run.sh` produces the full core-8 comparison table
   end-to-end in one command on the dev host.
2. Byte-equal stdout enforced — a deliberately-broken corpus
   program fails the bench before timing.
3. `bench/results/<ts>.json` validates the schema above; the
   markdown table renders median/min/RSS/size/build times per
   lane per bench.
4. `artifacts/baseline.md` committed: core-8 table on WSL x86_64
   with methodology preamble — this is WI-0052's zero point.
5. CI `bench` job exists, `edited`-gated, green on a manual
   dispatch; artifact upload verified.
6. Docs perf page lands the table; manifest validate passes.
7. No source/compiler changes — the WI is additive under `bench/`
   + CI + docs only.

## Risks

- **WSL timing noise** — WSL scheduler jitter inflates variance;
  N=5 median is sized for it, and per-bench workload sizing
  (10ms–2s) keeps noise fractional.
- **rustc/go toolchain drift on CI runners** — the leg pins
  `rustc -O`/`go build` versions via the existing setup steps'
  channels; version skew is reported in the results JSON header,
  not hidden.
- **Corpus rot** — a bench that stops byte-matching after a
  language/stdlib change fails loudly; that's the gate working,
  not flaking — failures carry the diff.
- **Susp benches on native** — `spawnscale`/`chanping` can't run
  native until the carve list frees them; spec'd `skip`+reason
  keeps the table honest rather than silently C-lane-only.

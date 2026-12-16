# WI-0051 plan — cross-language perf harness + baseline

Spec: `artifacts/spec.md`. Methodology: ADR-0036. Feeds WI-0052
(floors) + WI-0053 (build-time numbers). Tracker: #386.

Conventions carried: stage = one commit set; additive only —
`bench/`, ci.yml bench job, docs page. No compiler/runtime
changes. Every stage's gate is its own runnable proof.

## P51.1 — corpus sources (core-8 trios)

**Goal**: `bench/corpus/<name>.{oxl,go,rs}` exist for fib, loops,
slicechurn, mapops, concat, lines, chanping, hello — same
algorithm, byte-equal stdout across all four binaries
(oxl-C, oxl-native where carvable, go, rust).

1. Write each trio sized to ~10ms–2s runtime (spec contract).
2. Verify byte-equal stdout manually per bench — fix source-level
   output skew (trailing whitespace, formatting) at this stage,
   not in the driver.
3. Mark per-bench lane eligibility (`chanping`: C-only until
   carve list frees susp on native).
4. Gate: all 8 trios produce identical output on the dev host.

## P51.2 — the driver

**Goal**: `bench/run.py` + `bench/run.sh` implement ADR-0036
end-to-end.

1. Build step per binary: oxl both lanes (`--target c`,
   `--target native` — skip+reason where carved), `go build`,
   `rustc -O`; cold+warm build timing.
2. Correctness gate: run all four, diff stdout byte-equal —
   failure aborts the bench with the diff, pre-timing.
3. Timing: N≥5 subprocess runs, first dropped; median+min wall;
   per-child `wait4` rusage RSS; binary size.
4. Output: `bench/results/<ts>.json` (schema per spec) + printed
   markdown table; `--all` runs the extended corpus.
5. Gate: `bench/run.sh` end-to-end on core-8; deliberate-break
   test aborts pre-timing (acceptance #2).

## P51.3 — baseline

**Goal**: the committed zero point for WI-0052.

1. Full core-8 + extended run on the dev host (WSL x86_64).
2. `artifacts/baseline.md`: methodology preamble (ADR-0036
   summary) + tables per bench.
3. Sanity-read the table against discovery anchors (fib build
   ~40ms native vs ~260ms go) — flag, don't fix, drift >2×.
4. Gate: baseline committed; numbers internally consistent
   (median ≥ min; RSS ≥ binary size sanity).

## P51.4 — CI leg + docs page

**Goal**: report-only visibility + user-facing numbers.

1. `.github/workflows/ci.yml` `bench` job — `edited`-gated like
   the heavy legs; setup pins via existing channels; runs core-8;
   uploads `bench/results/*.json`; table into step summary.
   Never gates a merge.
2. `docs/` performance page: baseline table + methodology +
   "how to run" (`bench/run.sh`); manifest validate passes.
3. Gate: manual `workflow_dispatch`/`edited` run green with
   artifact uploaded; docs manifest validate clean.

## Dependency / risk notes

- No dependency on WI-0049/50 merges — additive paths only;
  susp benches stay `skip`+reason on native by design.
- rustc/go availability on the bench job's runner image: pin via
  the existing setup actions; record versions in the JSON header.
- This WI intentionally delivers measurement only — the
  temptation to tune while instrumenting is real and out of
  scope (WI-0052).

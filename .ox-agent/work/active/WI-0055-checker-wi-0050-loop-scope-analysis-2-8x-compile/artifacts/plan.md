# WI-0055 plan — checker lscope compile-time regression

Spec: `artifacts/spec.md`. Recon: `context/references/lscope-analysis-recon.md`.
Governing: ADR-0035 (fail-closed, verdict semantics frozen),
ADR-0036 (measurement methodology).

Approach: **measure first, optimize behind the parity oracle.**
Every stage gates on identical `(verdict, reason)` rows —
`OXL_LOOP_SCOPES=1` output is the oracle — so stages can land
incrementally and any stage that can't hold parity drops out
without semantic risk.

## Stages

- **S1 — Baseline + parity corpus**
  Build stage0 checker at `93a9cee^` (pre-WI-0050) and at HEAD on
  the same host; time `check.oxl` self-compile (the ~2x A/B
  surface) median-of-5 warm, first-run dropped, per ADR-0036.
  Capture `OXL_LOOP_SCOPES=1` verdict dumps for a loop-dense corpus
  (check.oxl itself + `tests/testdata/lscope/*` + a synthetic
  nested-loop file) as `artifacts/parity-baseline.txt`.
  Gate: baseline timings + parity dump committed to artifacts.

- **S2 — Fuse the cheap per-For scans**
  `for_scope_verdict` runs ~8 separate subtree walks before the
  escape analysis: `lscope_ops_bail`×2, `blk_susp_node`×2,
  `lscope_has_closure`×2, then binds/aliases/expr_bails/may_alloc.
  Fuse the three bail-class scans into one traversal returning a
  bitmask (defer/spawn | susp | closure), preserving exact bail
  precedence and `lswhy` codes. Verify `blk_susp_node`/
  `lscope_has_closure` memoization status first — drop fused work
  for already-memoized scans.
  Gate: lscope tests green + parity diff empty on corpus.

- **S3 — Bound the post-fixpoint sweeps**
  `lscope_recheck_susp`/`lscope_recheck_eff` re-walk EVERY non-extern
  Fn body program-wide. During `check_items`, record per-fn
  "has For with lsc candidate" (or per-file loop counts); skip
  `lscope_sweep` entirely for fns/files with zero For nodes, and
  skip mode-2 `lscope_eff_walk` for loops whose `lsc` can't be
  affected (no ceff/geff delta since verdict — verify the
  fixed-point actually revisits them before assuming).
  Gate: parity diff empty + sweep-count instrumentation shows
  the skip firing.

- **S4 — Allocation reuse (only if S2+S3 miss target)**
  `lscope_binds`/`lscope_aliases` allocate fresh SLists per loop;
  `ceff_key` builds `caller|file|lo` strings per lookup.
  Precedent: WI-0052's SalIAS edge-cell freelist (`8a1b04d`).
  Reuse lists across loops in one fn scope; intern ceff keys.
  Gate: same parity + measured delta justifies the churn.

- **S5 — Verify + measure**
  Full `tests/run.sh` (lscope sections ×2 kill-switch modes, C-emit
  probes, llvm-lane fixtures via `tests/llvm_lane.sh`), stage0
  self-compile timing vs S1 baseline — target ≤15% over
  pre-`93a9cee` per spec criterion 1. Record final numbers in
  `artifacts/results.md`; spec criterion 4 (CI leg headroom) is
  observed post-merge on the next release run, not gated here.

## Dependencies

```
S1 ──> S2 ──> S3 ──> S4? ──> S5
measure   fuse    bound    reuse    verify
```

S2/S3/S4 are ordered by expected value; each is independently
shippable behind parity. S4 is conditional — skip if S2+S3 hit
the ≤15% target.

## Risks / assumptions

- **Parity oracle coverage**: `OXL_LOOP_SCOPES` rows + ~70
  verdict tests + emission fixtures may not cover every bail
  path — corpus must include the `tests/testdata/lscope/` shapes
  AND check.oxl's own loops (the regression surface itself).
- **`blk_susp_node`/`lscope_has_closure` may already memoize** —
  S2 starts by checking; fusing a memoized scan wastes effort.
- **Mode-2 sweep necessity**: `ceff`/`geff` fixpoint can change
  callee summaries after verdicts ran — S3 must prove which
  loops the fixpoint can actually revisit before skipping.
- **Self-compile ≠ CI leg**: stage0 timing is the proxy; the spec
  accepts CI leg observation post-merge (criterion 4).
- Assumes `for_scope_verdict`'s env argument (post-merge env)
  doesn't hide per-iteration env rebuild costs — S1 profiling
  should confirm where time actually goes before S2 commits.

---
covers:
  - bootstrap/check/**
  - tests/check_lscope_test.oxl
  - tests/testdata/lscope/**
  - tests/run.sh
  - tests/llvm_lane.sh
  - bench/**
---
# Spec — checker lscope compile-time regression (WI-0055)

Status: draft
Upstream: WI-0050 (#396, `93a9cee`) introduced the regression;
discovery recon at `context/references/lscope-analysis-recon.md`;
governed by ADR-0035 (fail-closed escape analysis) and ADR-0036
(perf measurement methodology).

## Problem

WI-0050's implicit per-iteration scope analysis costs ~2.8x on the
macOS build-test leg (97m44s vs ~35min baseline, d-002) and ~2x on
checker self-compile A/B. `build-test-llvm` already hit its 90min
cap once (#433 attempt 1) — the regression is a standing CI-budget
risk on main, not a one-off.

## Scope

### In

- Reduce the checker-side cost of loop-scope analysis in
  `bootstrap/check/check.oxl` — the per-For verdict
  (`for_scope_verdict` and its callees) and the post-fixpoint
  re-sweeps (`lscope_recheck_susp`, `lscope_recheck_eff`,
  `lscope_global_clear`).
- Any correct optimization: fused/fewer traversals, memoization,
  cheap pre-filters, bounded sweeps, allocation reuse — the plan
  stage picks; the spec pins the outcome.

### Out

- Changing any loop-scope **verdict** (wrap/no-alloc/bail) or the
  emitted boundaries — semantics are frozen by ADR-0035.
- Runtime/codegen performance work (WI-0052 territory) and
  driver-level compile caching/dev-default (WI-0053).
- The `OXL_LOOP_SCOPES` audit format or `OXL_NO_IMPLICIT_SCOPE`
  kill-switch contract (both stay; their output must not change).
- Follow-up semantic issues tracked separately: #413/WI-0056
  (ceff fail-closed), #403/WI-0059 (call-arg retention),
  #414/WI-0057, #416/WI-0058.

## Contracts

- **Fail closed, always** (ADR-0035): an optimization may skip work
  only where skipping cannot turn a bail into a wrap. Where cheap
  filters decide "definitely safe", they must be conservative —
  a wrong "no escape" is a dangling pointer.
- **Verdict parity**: for every program, every For node's
  `(verdict, reason)` must be identical before and after the
  optimization. `OXL_LOOP_SCOPES=1` rows are the parity oracle.
- **Kill-switch parity**: `OXL_NO_IMPLICIT_SCOPE=1` behavior is
  untouched.
- **Audit rows**: `lscope_log_print` output format and content
  (post-sweep) unchanged for identical verdicts.

## Acceptance criteria

1. **Compile-time recovery**: checker self-compile time
   (`stage0.sh` check pass, or the documented A/B harness) returns
   to within **15% of the pre-`93a9cee` baseline** on the same
   host — i.e. recovers ≥ ~85% of the measured regression. Numbers
   recorded per ADR-0036 (median-of-N, same host/toolchain, both
   directions timed).
2. **Verdict parity**: `tests/run.sh` lscope sections pass
   unmodified — all ~70 `test_lscope_*` cases under default AND
   `OXL_NO_IMPLICIT_SCOPE=1`, plus C-emission probes.
3. **Emission parity**: `tests/testdata/lscope/` fixtures and the
   llvm-lane lscope/framesusp fixtures produce byte-identical
   output vs pre-change (golden or diff-verified).
4. **CI headroom**: post-merge, `build-test (macos-latest)` and
   `build-test-llvm` legs show ≥ 25% wall-time reduction vs the
   post-#396 numbers (97m44s / ~55-90min) on comparable runners —
   tracked via the next release run's leg durations, not a new
   gate.
5. **No semantic drift**: `spec_impact` of implementation runs
   declares conformance with ADR-0035; no spec file amended unless
   the change genuinely alters the contract (it should not).

## Verification hooks

- `bash scripts/stage0.sh` — stage0 self-compile (the ~2x A/B
  surface).
- `tests/run.sh` — full suite incl. lscope verdict + emission.
- `OXL_LOOP_SCOPES=1 ./target/oxl check <file>` — per-loop verdict
  dump for parity diffing on a corpus of loop-dense sources
  (check.oxl itself is the natural corpus).
- `git stash`-free A/B: time `93a9cee^` vs change on the same
  host for criterion 1.

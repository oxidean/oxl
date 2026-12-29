# WI-0055 recon: lscope analysis cost map (checker compile regression)

Discovered 2026-12-27 for WI-0055 — the ~2.8x compile-time regression
on main after WI-0050 (#396) merged implicit per-iteration scopes.

## Evidence

- `d-002` (discussion): post-merge macOS `build-test` leg ran 97m44s
  vs ~35min post-split baseline ≈ 2.8x; "consistent with the ~2x
  self-compile A/B plus suite additions". Now a standing CI-budget
  risk: `build-test-llvm` (90min cap) already timed out once on
  #433 attempt 1 and passed at ~55-85min on retry.
- WI-0050 shipped the checker verdict + 3-lane emission in `93a9cee`.

## Where the cost lives — `bootstrap/check/check.oxl` (16.7k lines)

The lscope machinery is ~2.4k lines, roughly lines 7500–10900.

### Per-`for` verdict — `for_scope_verdict` (~line 10698)

Called from `stmt`'s `parser.Node.For` arm (~line 10612) during
`check_items`. For EVERY For node it runs, in sequence:

1. `lscope_ops_bail(cond)` + `lscope_ops_bail(body)` — full walks
   (defer/spawn/go/select detection)
2. `blk_susp_node(cond)` + `blk_susp_node(body)` — suspension check
3. `lscope_has_closure(cond)` + `lscope_has_closure(body)` — closure
   scan (memoized per-node? verify)
4. `lscope_binds(body, nil)` — bind-list construction (allocates)
5. `lscope_aliases(ck, env, bound, body, nil)` — alias analysis walk
6. `lscope_expr_bails(cond)` + `lscope_stmts_bail(body)` — the
   escape/effect walk (largest; dispatches per node kind into
   `lscope_expr_bails`/`lscope_outer_write`/`lscope_callarg_bails`/
   `lscope_nested_match_bails`/`lscope_root_bails` etc.)
7. `lscope_may_alloc(body)` — alloc scan (type queries via env)

≈ 8+ separate AST traversals per loop, each O(subtree). Bodies nest,
so cost compounds on loop-heavy files (check.oxl itself has many
loops — it is the bootstrap checker).

### Post-fixpoint re-sweeps — `check_run_tail` (~lines 16080–16120)

After `susp_fixpoint`/`geff_fixpoint`, TWO more full-program passes:

- `lscope_recheck_susp` → `lscope_sweep(mode=1)` over every non-extern
  Fn body + every global `Let` init — clears wraps on suspending bodies
- `lscope_recheck_eff` → `lscope_sweep(mode=2)` over every non-extern
  Fn body — for each For with `items.lsc > 0`, runs
  `lscope_eff_walk` on cond AND body (callee-effect lookup via
  `lscope_ceff_bad` → `ceffm`/`ceffxm` maps, `ceff_add` sites at
  ~line 10853)

So every loop body is walked once in `for_scope_verdict`, then
potentially twice more in the sweeps (susp check + eff walk), plus
`lscope_global_clear` on inits.

### Supporting machinery

- `ceffv`/`ceffm`/`ceffxm` (Ck fields ~line 487): per-call-site
  callee-effect entries; `ceff_key` = caller|file|lo.
- `items.lkey`/`items.lsc` on `parser.Node.List` head cons: per-AST-
  loop verdict identity + state (set ~line 10625).
- `lscope_log_*` (9728–9758): `OXL_LOOP_SCOPES` debug audit rows.
- `for_scope_verdict` bail ordering: ops_bail → susp → closure →
  escape (`lscope_stmts_bail`) → `lscope_may_alloc` gate for the
  cheap `no-alloc` (2) vs `wrap` (1) verdict.

## Measurement handles

- `OXL_NO_IMPLICIT_SCOPE=1` — kill switch; A/B compile times with
  and without the whole feature (used for the ~2x self-compile A/B).
- `OXL_LOOP_SCOPES=1` — prints per-loop verdict rows post-sweep
  (also re-runs bail analysis for labeling — do NOT time with it on).
- `tests/check_lscope_test.oxl` — ~70 verdict cases; `tests/run.sh`
  section "oxl test: check loop-scope verdicts" (~line 364) runs them
  twice (default + kill-switch) plus C-emission probes.
- `tests/testdata/lscope/` — emission fixtures (incl. `framesusp.oxl`
  added by #396's llvm-lane split into `tests/llvm_lane.sh`).
- Methodology: ADR-0036 (median-of-N, byte-equal correctness gate,
  report-only CI). `bench/run.py` for compile-time numbers.

## Specs of record

- **ADR-0035** `context/decisions/ADR-0035-loop-scope-implicit-escape-safe.md`
  — the governing decision: fail-closed escape analysis, per-iteration
  boundary, `scope {}` manual control. Any optimization MUST preserve
  fail-closed semantics — wrong "no escape" = dangling pointer.
- **ADR-0036** — perf measurement methodology for before/after claims.

## Hypotheses for specify/plan (unverified — measure first)

1. The ~8 separate traversals per For are the dominant cost; a fused
   single-pass bail scan (or cheap pre-filters that skip
   `lscope_stmts_bail`/`lscope_may_alloc` for trivially-safe bodies)
   could recover most of the regression without semantic change.
2. Post-fixpoint sweeps re-walk every function body program-wide;
   skipping files/functions with no `lsc > 0` loops (or no For at
   all) bounds that pass.
3. `lscope_binds`/`lscope_aliases` allocate fresh SLists per loop —
   allocation churn on loop-dense files (cf. WI-0052's SalIAS
   freelist work, `8a1b04d`).
4. `ceff_add`/`ceffm` map ops per call site may dominate on
   call-heavy code — check key-string construction (`ceff_key`).
5. `blk_susp_node`/`lscope_has_closure` may already memoize — verify
   before counting them as full walks.

## Related work items / issues

- WI-0055 (this), WI-0053 (compile-time perf: native lane dev default
  + build caching — adjacent but driver-level, not checker),
  WI-0052 (runtime/codegen perf parity), WI-0054 (macOS CI budget —
  shipped; this regression is its residual risk).
- #413 (WI-0056): `lscope_ceff_bad` missing-key fail-open — touches
  the same `ceffm` lookup path.
- #403 (WI-0059): call-arg non-retention enforcement — will EXTEND
  `lscope_callarg_bails`; perf work should not conflict (same
  functions, different semantics).

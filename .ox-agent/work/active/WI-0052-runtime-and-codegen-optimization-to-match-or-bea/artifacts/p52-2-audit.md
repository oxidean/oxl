# P52.2 audit — own-alloc destructor pass

Measured on `oxl build cmd/oxl` self-emit with `-DOXL_RT_STATS`
counters (runtime/rt.c, this PR — build-time flag, zero cost off).

## Result

| metric | before | after | Δ |
|---|---:|---:|---:|
| own allocs | 12,608,489 | 1,543,223 | −87.8% |
| own bytes | 913,229,000 | 116,534,680 | −87.2% |
| rt_free calls | 0 | 0 | — |

Emit-only (`stage0.sh emit`): 7,454,357 → 1,227,792 own allocs (−83.5%).

`rt_free=0` is expected and now load-bearing: `own` handles cannot
cross the `rt_free(own void)` FFI boundary, so the drop path is the
`ck.salfree` freelist — same pattern `collections.Map` uses for
`MapNode` ("deleted nodes are recycled instead of freed").

## Attribution (gprof -pg arc counts, pre-change)

| caller | allocs | share | mechanism |
|---|---:|---:|---|
| check.sal_clone | 6,651,580 | 52.8% | branch snapshot/restore deep-copies the whole edge list |
| check.sal_del_name | 3,370,524 | 26.7% | rebind rebuilt the list minus one name |
| check.sal_live_only | 956,796 | 7.6% | dead-scope-gen filter rebuilt the list |
| lexlib.lex | 380,210 | 3.0% | token cells — residual, not addressed |
| parser.p_primary | 125,804 | 1.0% | node allocs — residual, not addressed |
| check.sal_absorb_to | 98,961 | 0.8% | join conses |
| collections.Map (new/set) | 152,403 | 1.2% | MapNode freelist exists; bucket/struct allocs remain |
| check.{vpr,borr,moved,sl,ll}_save/clone | ~240,000 | 1.9% | IList families — residual, not addressed |
| parser.p_* (other) | ~140,000 | 1.1% | residual |
| codegen.{gcall_plan,gav,gcall} | ~128,000 | 1.0% | residual |

The `sal_*` family was 88% of all own allocs — the branch-join
snapshot machinery in the checker.

## Fix shape

- `Ck.salfree`: dead-cell freelist. `salcell()` pops it before
  `new(SalIAS)`; `sal_release()` pushes a dead list's cells.
- Structural invariant (verified, relied upon): **no two live SalIAS
  lists ever share a cell** — `salcell`/`sal_clone`/`sal_absorb_to`/
  `sal_live_only`/`sal_del_name` all cons or relink into the result
  only. Every snapshot is a deep copy; nothing aliases cells across
  lists. That makes per-list release unconditionally safe.
- `sal_del_name` relinks kept cells (same prepend order as the old
  rebuild — traversal order preserved for fixpoint byte-identity) and
  pushes dropped cells to the freelist.
- 23 `sal_release` sites at every list drop: match arms, if/else joins,
  the `for` fixed-point (`shead`/`spost`/continue/break snapshots),
  select arms, and `ck.srep` overwrites.
- `shead`/`spre`/`sthen`/`sjoin`/`bst.sr`/`SnapL.sr` snapshots now
  release on discard instead of leaking per branch/loop.

## Secondary finding (not fixed here)

`heapmiss=5,584,361` (677MB) — non-own allocs missing the scope arena.
`ARENA_CAP=1MB` saturates almost immediately under the driver's ~1.6GB
scope-class churn; every subsequent alloc pays malloc + scope-mutex +
unlink + free instead of an arena bump. All 5.58M are bulk-freed
correctly (`bulkfree` matches) — it's a pure perf cost, not a leak.
Fix shape: arena segment chaining (allocate a second arena block when
the first fills) rather than per-block heap-tracking. Candidate for a
follow-up stage; the counters stay behind `-DOXL_RT_STATS` for it.

## Residual own classes (post-change ~1.54M)

- IList families (`icons`/`ll_clone`/`vpr_*`/`borr_*`/`moved_*`
  save/restore) — same freelist pattern applies, separate pass.
- Parser/lexlib cells — node allocs, lower churn.
- `ArmSt`/`BArmSt`/`LoopSt`/`SnapL` node structs — tiny, still `new()`
  per branch; `.sr` payloads are now recycled.
- `collections.Map` struct + Bucket slice — `MapNode` already
  freelists; the Map header itself is the leftover.

## Gate

Suite `tests/run.sh target/oxl`: green (see PR checks). Fixpoint:
gen1 == gen2 byte-identical — the freelist preserves list order and
diag emission order exactly.

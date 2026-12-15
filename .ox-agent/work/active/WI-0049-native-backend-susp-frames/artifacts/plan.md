# WI-0049 plan — native susp frames

Spec: `artifacts/spec.md`. Decisions: ADR-0032 (staging +
dispatch + frame model), ADR-0033 (x86 scope). Gate instrument:
`tests/native_carve.txt` delta per stage.

Conventions carried: stage = one commit set + its carve delta;
every stage ends with focused native tests green + `stage0` emit
fixpoint + `git diff --check` clean. Corpus files leaving the
carve list are removed in the same commit that makes them pass —
the list is the ledger.

## P9.1 — defer encode (plain fns)

**Goal**: `k_deferp`/`k_deferr` stop carving; corpus defer files
leave the list.

1. Thunk synthesis: `lower.oxl` gains a defer-thunk path — for
   each `k_deferp` site emit a generated `LirFn`
   (`<qn>$defer<N>`) that unpacks the env record and emits the
   planned call (direct `o.s` / indirect `o.a` / `rt_*` builtin).
   Env record layout = lane-side table {arg slots} + box ptr.
2. Entry/exit plumbing: fn entry emits `rt_defer_mark` → saved
   into a dedicated slot; each `k_deferp` emits env alloc +
   `rt_defer_push(thunk_addr, env)`; each `k_deferr` emits
   `rt_defer_drain_to(mark)`.
3. Encoder cases for `k_deferp`/`k_deferr` in `x86/enc.oxl` —
   these ops carry runtime calls, so they encode through the
   existing `x_call` marshalling with fixed rt symbols (the
   thunk address materializes via `k_leag`/local-label path).
4. Tests: defer fixture (LIFO order, register-time arg capture,
   drain on all exit paths incl. early ret); oracle-diff vs C
   lane; carve list updated.

## P9.2 — `k_clos` encode

**Goal**: closures stop carving.

1. Env record alloc: `rt_alloc_own` of `{callee_ptr, captures…}`
   lane-layout record; captures copied at `k_clos` site.
2. Callable boxing: produce the `{data, vtab}`-shaped callable the
   WI-0045 `x_callv` machinery consumes — rewrap forwarder fn
   generated per clos site (mirror of the `f:` forwarder pattern).
3. Encoder case for `k_clos`; boundary rule: closure over a susp
   frame field is a loud diag until P9.3 defines frame addressing
   (never silent).
4. Tests: closure fixtures through the oracle; carve delta #2.

## P9.3 — susp poll machines

**Goal**: susp fns lower + encode; susp call sites, vtab entries,
spawn/go/goin all work.

1. **Frame layout table** — per susp inst: `{RtScope* cur_scope;
   int state; RtFrame* child; RtDefer* _dmark; <result>; params…;
   locals…}` offsets computed lane-side (ADR-0032 fork 3);
   layout-assertion test vs rt.h `RtFrame` header.
2. **Susp-fn LirFn synthesis** — `lfn` susp path: poll signature
   `(frame*, task*) -> int`; prologue loads `fr->state` →
   `cmp`/`brc` dispatch to `s0`/resume blocks; ALL locals+params
   bound to frame offsets via `k_ld`/`k_st` (lslotaddr-style);
   exits set `cur_scope` + return RT_READY.
3. **Park sites** — susp call lowering replaces the
   `lower.oxl:2238` diag: child frame alloc (frame-table bytes) →
   header init → arg marshal → `fr->child`/`fr->state=k` → resume
   block → `call o_poll_child` → `brc` non-READY → save scope +
   `ret code`; READY → read `child->result` via existing
   conversion path.
4. **Task creation** — `k_frame` encode: `rt_task_new` /
   `rt_task_new_in` with poll fn addr + frame bytes (spawn/go/
   goin per `lexpr_frame`/`lexpr_goin` op fields).
5. **Vtab entries** — `RtSuspDesc`-shaped records for susp
   methods (`lower.oxl:4583` trap removed): `{poll, super, roff}`.
6. **Defer-in-frame** — `_dmark` at frame start; drains on
   completion/cancel per rt.c semantics.
7. Tests: every susp corpus file through the native lane +
   oracle; cancel/join fixtures; carve delta #3 → list empty or
   enumerated residue.

## P9.4 — sweep + gates

1. Regenerate `native_carve.txt`; any residue gets a per-entry
   disposition comment in the list header.
2. Full `tests/run.sh` on the rebuilt stage0 binary; fixpoint
   emit byte-identical.
3. run.sh lane-gate comment refreshed (carve list is now
   residue-only); spec `covers:` reconciliation clean.

## Dependency notes

- Stages are strictly ordered: P9.1's thunk machinery is the
  warmup for P9.3's poll-fn synthesis; P9.2's env boxing reuses
  P9.1's record layout; P9.3 depends on both.
- No external dependency — rt.c's executor/defer stack is
  already complete.

## Risk hooks (from spec)

- Frame layout drift vs `RtFrame` → layout-assertion test in
  P9.3.1 *before* any poll machine encodes.
- Late-added synthesized fns must clear the fn-list emit path —
  check before P9.1.1.
- `k_swt` stays carved — if susp lowering finds it needs swt for
  non-susp switches, that op lands as cmp/brc expansion in lower,
  not a new encoder case.

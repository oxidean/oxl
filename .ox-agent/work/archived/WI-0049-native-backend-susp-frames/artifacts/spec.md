---
covers:
  - bootstrap/codegen/native/**
  - runtime/**
  - tests/**
  - .github/workflows/ci.yml
---
# Spec — native susp frames (WI-0049 carve closure)

Status: draft for review
Upstream: WI-0043 spec.md §Suspension; ADR-0031 (carve contract);
ADR-0032 (this WI's decision package); discovery + brainstorm in
this WI's artifacts.

## Problem

The native lane answers every susp-using program with a `ud2` +
"fork-6 carve" diagnostic — 109 corpus files are tagged in
`tests/native_carve.txt`. ADR-0031 made that honest but it is a
coverage hole, not a design. WI-0049 removes the carve: defer,
closures, and susp poll machines all become real encodings on the
existing LIR op set.

## Scope

### In

- **`k_deferp`/`k_deferr` encode + thunk generation** for plain
  fns: `rt_defer_mark` at fn entry, generated thunk `LirFn` per
  defer site (unpacks env, calls the recorded callee — direct
  `o.s`, iface-indirect `o.a`, or `rt_*` builtin from `lrt_bname`),
  `rt_defer_push(thunk, env)` per site, `rt_defer_drain_to(mark)`
  at every exit. LIFO order and register-time arg capture are
  inherited from rt.c's task-scoped stack — the lane adds no drain
  semantics of its own.
- **`k_clos` encode** — closure env record + callee boxed into the
  callable shape WI-0045's callv/indirect machinery consumes.
- **Susp poll machines** — susp fns (`lx.f.susp == 1`, today
  diag'd at `lower.oxl:4338`) lower to per-inst
  `o_frm_<qn>`-equivalent frame + `o_poll_<qn>`-equivalent LirFn:
  - frame layout: `{cur_scope, state, child, _dmark, result,
    params…, locals…}` via a lane-side offset table (ADR-0032 fork
    3; CkRes stays read-only)
  - all susp locals frame-resident (ADR-0032 fork 4); params
    marshalled into the frame by the *creator* (spawn/go/goin and
    susp call sites)
  - resume dispatch: `fr->state` → `cmp`/`brc` chain to resume
    blocks (ADR-0032 fork 2; `k_swt` stays carved)
  - park sites: inline op sequence — build/keep child frame,
    `fr->state = k`, `o_poll_child`, non-READY → save `cur_scope`,
    return code (ADR-0032 fork 5)
  - susp call sites (`lower.oxl:2238-2241` diag removed), susp
    vtab `RtSuspDesc` entries (`lower.oxl:4583-4584` trap removed),
    `spawn`/`go`/`goin` task creation via `rt_task_new`/
    `rt_task_new_in` with correct frame bytes
  - defer-in-frame: `_dmark` recorded at frame start; drains at
    frame completion/cancel per rt.c semantics
- **Corpus accounting**: `tests/native_carve.txt` shrinks to zero
  (or an explicitly-enumerated residue list with per-entry
  disposition); run.sh carve gate unchanged in mechanism.
- **Stage0 snapshot regen** (native pkg lives in `cmd/oxl`'s emit
  path → snapshot + fixpoint gates apply).

### Out

- `k_swt` jump tables (stays carved per ADR-0032; revisit on merit)
- Liveness-driven local promotion (v2 opt; all-locals-in-frame is
  the landing rule)
- Closure captures over susp-frame fields (bounded separately —
  see Risks)
- `defer assert` / non-`rt_` builtins (WI-0045 loud-diag
  disposition carries)
- AArch64/COFF faces of any of this (WI-0046/0047)

## Contracts

- **Executor protocol (binding)**: `RtPoll(RtFrame*, RtTask*) ->
  RT_READY|RT_PENDING|RT_CANCEL`; `rt_task_new(poll, bytes)` /
  `rt_task_new_in(scope, poll, bytes)`; frame header fields read
  by rt.c: `cur_scope`, `state`, `child`, `_dmark`, `started`.
  Layout asserted field-for-field against `RtFrame` in rt.h —
  never assumed (ADR-0013 fork 4).
- **Caller-side susp call**: child frame alloc → header init → arg
  marshal → `fr->child`, `fr->state = k` → resume label →
  `o_poll_child` → non-READY propagates (scope saved/restored) →
  READY reads `child->result` through the same conversion path a
  plain call would (`retk2`/sret conventions included).
- **Defer drains**: `rt_defer_push(fp, env)` /
  `rt_defer_drain_to(mark)` are the only drain primitives;
  `task_defers_drain` covers task teardown — a susp fn's `_dmark`
  must not leak defers across park boundaries.
- **Determinism**: emitted bytes stable across hosts
  (ADR-0006); thunk/poll fn naming deterministic.
- **verify_lir**: new op uses must satisfy existing checks
  (required operands set, terminator-last, deferp callee present);
  frame-slot accesses use existing `k_ld`/`k_st`/`lslotaddr` forms.

## Acceptance

Per stage, gated on `tests/native_carve.txt` delta (ADR-0031's
enumerable-hole rule):

1. **Defer stage** — corpus files whose only carve cause is defer
  leave the list; defer ordering/arg-capture covered by oracle
  tests vs the C lane (defer.oxl-class fixtures, incl. drain on
  early return + panic-free paths).
2. **Closure stage** — closure corpus files leave the list;
  capture + call-through parity fixtures.
3. **Susp stage** — remaining carve files leave the list: spawn/go/
  goin, susp call sites, susp methods via vtab, defers inside susp
  frames, cancel/join propagation. Full `tests/run.sh` under the
  native lane on linux-x64 with zero unlisted fork-6 diags;
  differential oracle vs `--emit c` byte-clean on the whole corpus.
4. **Gate** — `native_carve.txt` regenerated to empty-or-residue;
  run.sh gate text updated; stage0 snapshot at fixpoint.

## Phases (implementation stages)

- **P9.1 defer** — thunk generation + mark/push/drain calls;
  carve delta #1
- **P9.2 clos** — env record + boxing; carve delta #2
- **P9.3 susp machines** — frame layout table, susp-fn LirFn
  synthesis, resume dispatch, park sites, call/vtab/task-creation
  paths; carve delta #3 → list exhausted
- **P9.4 sweep** — residue dispositions, gate/docs, snapshot
  fixpoint

## Risks

- **Frame layout bugs corrupt the executor silently** — the poll
  header is read by rt.c field name, not by the lane; mitigated by
  a layout-assertion test (emit `o_frm_*` offsets and diff vs
  rt.h's `RtFrame`) plus the differential oracle.
- **Register pressure**: all-locals-in-frame trades speed for
  correctness; spills go through the existing slot machinery —
  measured, not assumed, via corpus timing.
- **Closure-over-frame-field captures** — a closure escaping a
  susp fn references frame storage that outlives the stack model;
  stage 2 must either prove capture-path exclusion or extend env
  boxing to frame fields (bounded in implementation, disallowed
  silently never).
- **Codegen order**: thunk/poll LirFns are synthesized after the
  parent — the emit path must accept late-added fns (WI-0045's
  fn-list mechanics already regen-aware).
- **x86-only**: this WI lands the x86_64+ELF face only; the carve
  list stays x86-scoped — WI-0046 inherits whatever susp surface
  exists at its start (recorded decision, not drift).

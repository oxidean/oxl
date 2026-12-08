# WI-0036 brainstorm — rt.mjs settle_common trap-in-defer (issue #304)

## Problem restated

`settle_common` (rt.mjs:688-696) restores `tls_task`/`tls_scope` then calls
`task_defers_drain(t)` with no catch. `run_task`'s try only wraps `t.poll`
(721-740), so a defer that traps (`rt_trap` → `{__oxl_trap, code}`) or suspends
(`task_unwind` → `{__oxl_unwind}`) mid-drain escapes through `drain()` (the
setImmediate pump, 143-155) as an uncaught exception: node kills the process,
`t._resolve` never fires, `task_release_frame` never runs — settle + frame leak,
and no `escaped top scope` line because the queued parent never runs.

## Options

**A. Literal fix — wrap `settle_common`'s drain in `settle_skipped`'s catch.**
One try/catch around `task_defers_drain(t)`, swallow `__oxl_trap`/`__oxl_unwind`.
- Pros: smallest diff, exactly the issue text.
- Cons: preserves two latent divergences from the C lane — the catch swallows
  ONCE so remaining defers drop (each defer pops before `fp()`, so an N-defer
  task loses the rest), and `rt_trap` clears `tls_task` (893) which is never
  re-restored. Also loses the C lane's trapped bookkeeping (run_task's setjmp
  re-landing marks `trapped=1`).

**B. Guarded drain loop shared by both settle paths.** A
`task_defers_drain_guarded(t)` helper — `while (t.defers)`: restore
`tls_task`/`tls_scope`, try `task_defers_drain`, catch `__oxl_unwind`/
`__oxl_trap` and mark trapped; anything else (`__oxl_fatal`, genuine JS faults)
rethrows. `settle_common` ORs the flag into `trapped` (C `run_task` parity —
its setjmp cannot distinguish poll-trap from drain-trap). `settle_skipped`
keeps `task_release_frame(t, 0)` (C `worker` cancel-drain hardcodes 0).
- Pros: exact C-lane parity — the C drain sits under live `setjmp` so a
  trapping defer longjmps back, restore re-runs, and the drain CONTINUES
  (run_task:780→805-808, worker:871-877, task_wrap_frame). Fixes
  `settle_skipped`'s drop-remaining-defers variant of the same bug class.
- Cons: touches both functions; slightly more code than A.

**C. Catch inside `task_defers_drain` itself.**
- Cons: wrong layer — the drain is also the shape callers expect to THROW
  through in the tls_defers contexts; folding tls restore into it hides the
  contract. Rejected.

## Recommendation: B

C parity is the spec of record here (issue #304's own fix text says
"re-restoring tls before continuing the drain" — continue = the loop, not a
single swallow). The helper keeps both settle sites honest and prevents the
N-defer drop.

## Test strategy

`tests/defer_trap.oxl` (new, pure runtime — JS socket natives are trap21):
spawned task with `defer boom()` (assert(false)) + `assert(false)` body and an
earlier-registered surviving defer — body traps, drain traps, lane must still
reach `escaped top scope` (rt.mjs:394 / rt.c:1243 contract). Register in the
js_trap + llvm l2_trap + native trap lists in tests/run.sh. Broken JS lane:
uncaught throw in `drain()` → non-zero WITHOUT the marker.

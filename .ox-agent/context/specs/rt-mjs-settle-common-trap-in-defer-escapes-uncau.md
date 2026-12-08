---
covers:
  - runtime/rt.mjs
  - tests/defer_trap.oxl
  - tests/run.sh
---

# WI-0036 spec — guarded settle drain in rt.mjs (issue #304)

Direction: **ADR-0021** — a shared `task_defers_drain_guarded(t)` loop used by
`settle_common` and `settle_skipped`, mirroring rt.c's setjmp-guarded drains.

## 1. Problem

`settle_common` (rt.mjs:688-696) runs `task_defers_drain(t)` with no catch.
`run_task`'s try wraps only `t.poll` (721-740), so a defer that traps or
suspends mid-drain escapes through `drain()` into node's event loop as an
uncaught exception. Observable: the process dies without `escaped top scope`
(broken) vs printing it (fixed, after scope propagation completes).

`settle_skipped` (701-713) catches once but drops remaining defers and never
re-restores `tls_task` (cleared by `rt_trap`, 893).

## 2. Change surface

| file | change |
|---|---|
| `runtime/rt.mjs` | new `task_defers_drain_guarded(t)`; `settle_common` and `settle_skipped` call it |
| `tests/defer_trap.oxl` | NEW: body-trap + defer-trap regression shape |
| `tests/run.sh` | register `defer_trap` in the trap-exit lists (native, llvm l2, js) |

## 3. Contract

`task_defers_drain_guarded(t)`:
```
while (t.defers) {
  tls_task = t
  tls_scope = t.scope
  try { task_defers_drain(t) }
  catch (e) {
    if (!e || (!e.__oxl_unwind && !e.__oxl_trap)) throw e
    trapped = 1
  }
}
return trapped
```

- Loop = C's setjmp re-entry: a trapping defer throws through `rt_trap`
  (tls cleared), restore re-runs, drain continues — popped defers never
  re-run.
- `settle_common(t, trapped)`: `trapped |= task_defers_drain_guarded(t)` —
  C `run_task` cannot distinguish poll-trap from drain-trap; both mark.
- `settle_skipped`: call guarded, still `task_release_frame(t, 0)` —
  C `worker()` cancel-drain hardcodes 0.
- `__oxl_fatal` / non-sentinel throws propagate (loud exit, same as
  `run_task`'s else-branch).

## 4. Acceptance

- [ ] `tests/defer_trap.oxl` exits non-zero with `escaped top scope` on all
      three lanes (native, llvm l2, js) — on unfixed rt.mjs the js lane
      crashes WITHOUT the marker (verified empirically before landing).
- [ ] Surviving defers run after a mid-drain trap (a second defer still
      executes — verified in the probe).
- [ ] Existing js-lane corpus still green (`defer_order`, `orphan_join`,
      `select_cancel`, `cancel_join` unaffected).
- [ ] No rt.c change — C lane already correct post-#302.

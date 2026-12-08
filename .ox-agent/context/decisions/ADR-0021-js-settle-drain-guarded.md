# ADR-0021: JS lane settle drains run under a guarded loop (rt.mjs parity with rt.c)

Status: accepted (WI-0036, issue #304)

## Context

`runtime/rt.mjs`'s `settle_common` restores `tls_task`/`tls_scope` then calls
`task_defers_drain(t)` unguarded — a defer that traps (`{__oxl_trap}`) or
suspends (`{__oxl_unwind}`) escapes through `run_task` into `drain()` (the
setImmediate pump) as an uncaught exception. The task never settles:
`_resolve` never fires, `task_release_frame` never runs, and the queued
parent never observes the cancel — a silent hang/crash class that only the
JS lane has, because rt.c's drains all sit under a live `setjmp`.

`settle_skipped` has the catch the issue points at, but it swallows once:
`rt_trap` clears `tls_task` before throwing, and each defer pops before
`fp()` runs — so a trap mid-drain drops every remaining defer.

## Decision

A shared `task_defers_drain_guarded(t)` runs the drain as a loop —
`while (t.defers)`: re-restore `tls_task = t` / `tls_scope = t.scope`,
`try { task_defers_drain(t) } catch (e)`, swallow `__oxl_unwind`/`__oxl_trap`
and mark trapped, rethrow anything else (`__oxl_fatal`, genuine JS faults).
`settle_common` ORs the flag into its `trapped` argument; `settle_skipped`
calls it and still settles `task_release_frame(t, 0)`.

## Rationale

- Exact C-lane parity: rt.c's `run_task`/`worker`/`task_wrap_frame` all keep
  the drain inside the `setjmp` region, so a trapping defer longjmps back,
  the restore re-runs, and the drain continues — the helper is the same
  re-entry loop in JS.
- `settle_common`'s `trapped` OR matches `run_task` semantics: its `setjmp`
  cannot distinguish a poll-trap from a drain-trap — both mark trapped.
- `settle_skipped`'s hardcoded `0` matches the `worker()` cancel-drain, which
  settles `task_release_frame(t, 0)` unconditionally.
- Non-sentinel throws propagate — same loud-exit contract `run_task` keeps
  for genuine JS faults.

## Consequences

- Defer traps during settle no longer hang/crash JS-lane processes: the task
  settles, scope propagation reaches `escaped top scope` like every other
  trap.
- All remaining defers run even when an earlier defer traps — matching C.
- Tests: `tests/defer_trap.oxl` joins the trap-exit lists (js, llvm l2,
  native) asserting `escaped top scope` + non-zero exit.

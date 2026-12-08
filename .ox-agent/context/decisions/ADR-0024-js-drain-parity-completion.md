# ADR-0024 — JS lane drain parity: pop-incrementally and keep the external drain-trap

## Status

Accepted — completes the parity arc of ADR-0021 (settle-drain guard).

## Context

Two pre-existing rt.mjs divergences from rt.c surfaced during #310
review (oxl#312, oxl#313):

- `rt_defer_drain_to` snapshots the defer head into a local and writes
  the slot only after the loop — a mid-drain trap leaves already-run
  defers queued, which the (now-guarded) settle drain then re-runs.
  rt.c mutates `*hp` incrementally: pop-before-run per node.
- `settle_skipped` settles every cancelled-after-start task with
  `task_release_frame(t, 0)`. rt.c keeps the drain-trap flag for
  external tasks (`rt_run_root`/`task_wrap_frame`-driven) — it is the
  root's exit code — and drops it only for pool tasks.

## Decision

- `rt_defer_drain_to`: loop on the live slot (`defer_head()`), popping
  each node off `t.defers`/`tls_defers` before `fp()` — identical
  pop-before-run invariant to `task_defers_drain`.
- `settle_skipped`: capture the guarded drain's trapped flag and settle
  `task_release_frame(t, t.external ? drained : 0)` — external tasks
  propagate the drain-trap to `rt_run_root`'s return; pool tasks keep
  worker()'s settle-0 semantics.

## Consequences

- A nested `rt_run_root` cancelled-after-start whose defer traps now
  exits 1 like C; pool-task cancel semantics unchanged.
- Mid-drain traps can never re-run defers — the pop-before-run
  invariant `task_defers_drain_guarded` relies on now holds in
  `drain_to` too.

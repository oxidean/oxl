# ADR-0025 — task_release_frame walks cur_scope on every exit

## Status

Accepted — extends the drain-parity arc (ADR-0021, ADR-0024).

## Context

`task_release_frame(t, trapped)` gated the `fr->cur_scope` orphan walk
on `!trapped`, under the invariant that a trapping task's inner scopes
were orphan-marked by `rt_trap` while its stack was live. That held
for poll-time traps: the trap walks `tls_scope` — at-or-deeper than
`fr->cur_scope` on a live stack — contiguously up to `t->scope`.

Drain-time defer traps (guarded drains landed in #304/#310; the
external-task flag-keeping arm in #312/#320) break it: the settle path
restores `tls_scope = t->scope` before draining, so a defer's
`rt_trap` marks only `t->scope` itself. The frame's inner chain is
never orphan-marked, and `trapped` being set skips the release walk —
the inner scope leaks (cancelled but never torn down; in rt.c its
struct lives in the about-to-be-freed frame).

## Decision

Walk `fr->cur_scope` in `task_release_frame` on **every** exit,
stopping the walk at any scope already `dead`:

- Dead scopes end the walk — teardown committed there under rt_trap's
  own contiguous pass, which already marked or drained everything from
  there to `t->scope`. Their mutex is destroyed, so the check is a
  lock-free read of frame memory before `oxl_mu_lock`.
- Live scopes rt_trap already orphan-marked re-walk idempotently:
  `orphan`/`cancel` re-set, the temp pending ref added and dropped,
  the wake pass re-claims nothing (`park_claim` fails the second
  time).
- rt_trap itself is unchanged — its chain semantics stay anchored at
  trap-time `tls_scope`.

The same edit lands in both lanes identically (rt.mjs has no mutexes;
`x.dead` is a stable flag on GC-held memory).

## Consequences

- A cancelled-after-start frame whose drain-time defer traps now
  orphans its inner scopes: children settle, pending drains, teardown
  runs (chans close, sync objects die, the frame-hold protocol holds).
- `trapped` no longer gates scope teardown — it only decides the
  settle return code / propagation path, matching its other uses.
- Verified: C probe on rt.c internals + node probe on the real
  `drain()`→`settle_skipped` path, both discriminating
  patched-vs-unpatched; `tests/defer_trap.oxl` carries a third scope
  exercising the path end-to-end on both lanes.

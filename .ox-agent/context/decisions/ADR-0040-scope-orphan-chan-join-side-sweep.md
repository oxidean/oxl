# ADR-0040: same-scope orphan chan deadlock — join-side orphan sweep

Status: accepted (WI-0057, #414) — 2027-01-01

## Decision

Fix the same-scope orphan deadlock (`scope { ch := smkchan(...,
curscope()); go waitkick(ch); ... }`) with a **join-side orphan
sweep**: when a scope's pending count remains positive after a child
settles, evaluate whether every remaining pending holder is a task
parked on a chan owned by that same scope; if so, run
`rt_chan_teardown` on exactly those chans so the orphans wake with
the normal chan-closed result (`chan_res = 0`), run their epilogues,
and drain `pending` to zero.

The sweep hooks `scope_done` — the single funnel that observes
"child settled, pending remains" on both the `join_wait` cv path and
the `join_poll` frame-task path.

## Supporting bindings

- **Preserve legitimate communication.** The existing rt.c ordering
  note rejects close-before-join because siblings may still be
  talking through scope chans. The sweep must therefore fire only
  when no pending task can still send — the predicate is the design,
  not the teardown itself.
- **Reuse the existing wake semantics.** `rt_chan_teardown` already
  wakes recv/send/sel waiters with `chan_res = 0` (chan-closed),
  which is a benign, already-supported result — no cancel semantics,
  no new error surface.
- **No per-scope running-task census exists.** `pending` is a bare
  count covering running tasks and child-scope holds; `s->parked`
  lists only suspended tasks. Specify must construct a sound
  predicate — e.g. accounting that proves every pending holder is
  parked on an own-scope chan — or a conservative variant sweeping
  only chans with provably zero senders. A race-dependent sweep
  (teardown while a running task could still send) is unacceptable.
- **Scope of the fix is same-scope only.** Transitive orphans
  (parked on a foreign scope's chan that is itself stuck) remain a
  separate, harder problem — #414's repro is strictly same-scope.
- **`WK_SEL` waiters need arm-level care**: a select parked across
  own+foreign chans wakes with the own arms closed — must match
  existing per-arm close semantics.

## Rejected alternatives (recorded for disagreement)

- **Close-before-join reorder** — kills legitimate sibling
  producer/consumer patterns on scope chans (`tests/chan_own.oxl`).
- **Park-refusal during join** — misses the actual repro (the worker
  parks before join begins; `join_wait` has no in-progress marker)
  and false-positives on comms that start mid-join.
- **Park-time marking alone** — the #414 worker parks before join;
  a counter without the sweep changes nothing. May be added later as
  a cheap pre-filter if profiling demands.
- **Document-only / wontfix** — #414 explicitly asks for a fix;
  retained only as fallback if no sound cheap predicate exists.

## Refinement (specify stage, 2027-01-01)

The specify stage replaced "run `rt_chan_teardown` on those chans"
with a **surgical early-close**: a new `RtChan.orphan_close` flag
plus selective wake of only `park_scope == s` waiters, leaving the
chan open for foreign parties. Rationale: `rt_chan_teardown` sets
`closed = 1`, which would cut off foreign senders/receivers/selectors
on an escaped chan ref earlier than the normal post-join teardown —
a semantic change the predicate cannot fully exclude. `orphan_close`
gives own-tasks (`t->scope == ch->owner`) closed-chan behavior while
foreign ops ignore the flag; the chan still closes normally at
`rt_scope_finish`. The `pending == ownchan_waiters` equality is the
sound decomposition of the bare `pending` count. Full design in the
WI-0057 spec artifact.

## Consequences

- The #414 repro shape resolves: orphaned workers observe chan-close
  and exit; scope join completes instead of deadlocking.
- Programs that today deadlock silently now complete — strictly more
  programs run to termination; no working program changes verdict
  IF the predicate is sound (this is the risk the spec must retire).
- `tests/chan_own.oxl` and sibling-communication patterns must stay
  green unchanged — they are the false-sweep canaries.
- New test under `with_timeout` (cancel_join.oxl pattern) converts
  any regression back into a loud timeout failure.

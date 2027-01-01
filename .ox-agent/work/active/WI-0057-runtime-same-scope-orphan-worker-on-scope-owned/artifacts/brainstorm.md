# WI-0057 brainstorm — #414 same-scope orphan chan deadlock

## Problem restated

`scope { ch := smkchan(Kick,0,curscope()); go waitkick(ch); return 7 }`
deadlocks: the scope's join waits on `pending > 0`, the only pending
task is a same-scope worker parked on the scope's OWN chan, and chan
teardown (`scope_chans_teardown`) only runs after join
(`rt_scope_finish` → post-join). Circular wait, no timeout, no error.

The rt.c:2565-2576 comment documents the ordering deliberately
(close-before-join would cut off legitimate child communication) and
already names this orphan shape "a program bug in the join model" —
#414 asks for it to be FIXED, not just documented.

## Machinery facts that constrain the design

- `s->parked` lists every task suspended inside scope `s`
  (`park_add`/`park_add_scoped` register on `t->scope`); chan waiters
  carry `waitobj = ch`, `waitkind ∈ {WK_RECV, WK_SEND, WK_SEL,
  WK_TRECV, WK_TSEND}`; joiners are `WK_JOIN`; sleepers `WK_SLEEP`.
- `s->chans` lists scope-owned chans (`rt_mkchan_scoped`);
  `rt_chan_teardown` marks closed, drops payloads, and wakes all
  recv/send/sel waiters with `chan_res = 0` — the woken worker sees a
  normal chan-closed result and can run its epilogue to exit.
- `scope_done` decrements `pending` on every child settle and wakes
  `join_task` / signals `cv` only at `pending <= 0` — the single
  funnel where "still stuck" is observable.
- `pending` is a bare count: live child tasks (running OR parked) +
  child-scope holds (heap scopes take pending on `arena_owner`). There
  is NO per-scope list of running tasks — only `s->parked`.
- Teardown wake semantics already exist and are benign: woken workers
  get chan-closed, not cancel/error.

## Options

### A — join-side orphan sweep (recommended)

When `scope_done` leaves `pending > 0` (and at join entry), evaluate
whether every remaining pending holder is a task parked on this
scope's own chans; if so, `rt_chan_teardown` exactly those chans.
Waiters wake with chan-closed, run epilogues, `scope_done` drains
pending to 0, join completes.

- Pros: fixes the exact #414 shape; preserves legitimate sibling
  communication (sweep only fires when no running task can still
  send); reuses `rt_chan_teardown` wake machinery; no language
  semantics change — orphaned workers observe a closed chan.
- Cons / open questions:
  - **The predicate is the whole problem.** `pending` counts running
    tasks and child-scope holds that never appear on `s->parked`. A
    running task about to `send` on an own-scope chan would be killed
    by a premature sweep → working program becomes failing program.
    Safe trigger likely needs "no pending holder is running" — which
    requires either a per-scope running-task census (new state) or a
    conservative approximation (e.g. sweep only when pending ==
    own-chan-parked count AND no child scopes outstanding). Specify
    must prove the predicate can't false-positive.
  - Transitive orphans (worker parked on a FOREIGN scope's chan that
    is itself stuck) are out of scope for the first cut — #414's repro
    is strictly same-scope.
  - `WK_SEL` waiters parked across own+foreign chans: tearing down
    own chans wakes the sel with partial arms — semantics need care
    (sel already handles chan close per-arm).

### B — park-time marking + join check

When `chan_park_recv`/send/sel parks a task on a chan owned by
`t->scope`, bump a per-scope `ownchan_parked` counter; join consults
it. Alone it changes nothing (the #414 worker parks BEFORE join
starts) — it only supplies a cheap pre-filter for A's predicate.

- Pros: cheap, narrows when the expensive sweep evaluation runs.
- Cons: insufficient alone; adds state that must be maintained on
  every wake/unpark path (park_claim/park_del asymmetries).

### C — close-before-join reorder (rejected, recorded for disagreement)

Run `scope_chans_teardown` before the join wait. The existing comment
already rejects this: it cuts off children legitimately
communicating through scope chans (producer/consumer pairs inside
one scope is a supported pattern — `tests/chan_own.oxl` exercises
it). Preserved here because it is the obvious-but-wrong fix a future
reader will propose.

### D — park-refusal during join (rejected as primary)

If a scope's join is in progress, refuse same-scope chan parks with
an error instead of parking. Misses the actual repro (worker parks
before join begins — no join marker exists yet in `join_wait`, which
is a bare `cv_wait`), and false-positives on legit comms that start
after join begins but resolve before pending drains. Would need a
`joining` flag plus still can't cover pre-join parks.

### E — document-only / wontfix (fallback)

Rule the orphan shape a program bug per the existing comment. #414
explicitly asks for a fix; keep only as fallback if A's predicate
proves infeasible without unacceptable runtime cost.

## Recommendation

**A**, with B's counter as an optional pre-filter if profiling
demands it. The crux for specify/plan: construct a predicate over
`s->parked` + `pending` + child-scope state that proves "no pending
task can still send on an own-scope chan" — or a weaker variant that
sweeps only chans with zero possible senders. If no cheap sound
predicate exists, escalate back toward E rather than shipping a
race-dependent sweep.

## Test plan seed

- New `tests/` .oxl repro (shape from #414) run under `with_timeout`
  like `tests/cancel_join.oxl` — deadlock becomes timeout→FAIL.
- Positive control: sibling producer/consumer on scope chan must
  still pass (no false sweep).
- `tests/chan_own.oxl` must stay green unchanged.

---
covers:
  - runtime/rt.c
  - runtime/rt.h
  - tests/**
---
# Spec — same-scope orphan chan deadlock fix (WI-0057, #414)

Status: draft
Upstream: issue #414; discovery at
`work/active/WI-0057-*/artifacts/discovery.md`; direction per
ADR-0040 (join-side orphan sweep); no spec of record governs
scope/chan join semantics — rt.h contracts + the rt.c:2565 ordering
note are the design authority.

## Problem

`scope { ch := smkchan(Kick,0,curscope()); go waitkick(ch); return 7 }`
deadlocks: the scope join waits on `pending > 0`, the only pending
tasks are same-scope workers parked on the scope's OWN chans, and
`scope_chans_teardown` runs only after join (`rt_scope_finish`).
Circular wait, no timeout, no error — the process hangs.

## Design (per ADR-0040, refined at specify)

**Predicate — `scope_orphan_check(RtScope *s)`**, evaluated under
`s->mu`:

- Walk `s->parked`; count *own-chan waiters* — tasks whose
  `waitkind` is `WK_RECV`/`WK_SEND`/`WK_TRECV`/`WK_TSEND` with
  `waitobj` an `RtChan*` whose `owner == s`, or `WK_SEL` whose
  `RtSel` has `sel->t == t` AND every `sel->w[i].ch->owner == s`.
- `WK_JOIN`/`WK_SLEEP` entries and waiters on foreign chans are not
  counted — they are pending holders that can still make progress,
  so they correctly block the sweep.
- Fire only when `ownchan_waiters == s->pending` AND `pending > 0`:
  every pending holder is parked on an own-scope chan, so no
  same-scope task is running and none can send — the deadlock shape.
  (`pending` is a bare count; equality is the sound decomposition —
  any running task, child-scope hold, temp hold, or foreign-chan
  park makes the count smaller and suppresses the sweep.)

**Action — surgical early-close, NOT teardown:**

- For each chan in `s->chans` (snapshot under `s->mu`; membership is
  stable per the existing teardown comment): set a new
  `RtChan.orphan_close` flag under `ch->mu`, then wake ONLY the
  waiters whose `park_scope == s`, mirroring `rt_chan_teardown` /
  `rt_close` semantics per waitkind:
  - `WK_RECV`: unlink own node, `park_claim`, `chan_res = 0`, wake.
  - `WK_SEND`: unlink own `SendReq`, reclaim payload via
    `drop_elem` when present, wake — the sender's retry observes
    `orphan_close` and completes silently (same rule as `closed`).
  - `WK_TRECV`/`WK_TSEND`: `cv_broadcast` under `ch->mu`; they
    re-check on wake (mirror `scope_cancel_wake` handling).
  - `WK_SEL` (all-own arms only): unlink each `SelW` from its own
    chan's `selq`, claim the sel (`winner = slot`, `chan_res = 0`),
    wake — first chan to process wins the claim; later chans skip.
  - Foreign waiters (`park_scope != s`) stay linked and parked.
- The chan itself stays OPEN (`closed` untouched): foreign
  senders/receivers/selectors see zero behavior change. When the
  orphans exit, `pending` drains, join completes, and the normal
  `scope_chans_teardown` closes the chan for everyone else.

**`orphan_close` semantics in the chan ops** (`rt_send_poll`,
`rt_recv_poll`, thread variants, sel arm paths): an operation whose
task has `t->scope == ch->owner` observes closed-chan behavior
( recv → `chan_res = 0` READY; send → silent READY + `drop_elem`
reclaim). Operations from any other scope ignore the flag entirely.
This covers own-tasks that wake and re-issue chan ops after the
sweep, and own-SEND waiters whose retry must terminate.

**Trigger points** — `scope_orphan_check` runs:

1. In `scope_done` after `pending--`, when `pending > 0` remains
   (covers both `join_wait` cv path and `join_poll` frame path).
2. At `rt_scope_join_wait` entry before `cv_wait`, and after
   `rt_scope_join_poll` registers `join_task` (covers orphans
   already parked before join begins — the #414 shape).
3. After a successful park on a chan where `ch->owner == t->scope`
   (covers orphans that park after join began — otherwise no
   `scope_done` fires to re-trigger). Implement inside
   `park_add_scoped`/the chan park helpers where `waitobj`/`obj` is
   known to be an `RtChan*`.

## Scope

### In

- `runtime/rt.c`: `RtChan.orphan_close` field; `scope_orphan_check`
  + per-chan surgical wake helper; `orphan_close` checks in the
  frame-task chan ops (`rt_recv_poll`, `rt_send_poll`, select arm
  paths, thread `WK_TRECV`/`WK_TSEND` wake checks); trigger calls at
  the four sites above.
- `runtime/rt.h`: no contract change expected (`orphan_close` is
  internal to rt.c's `RtChan`).
- Tests: new repro + positive controls (below).

### Out

- Transitive/foreign-chan orphans (a task parked on a chan owned by
  a DIFFERENT scope while its own scope joins) — different deadlock
  shape, not #414's repro.
- `WK_SEL` waiters with mixed own/foreign arms — not counted
  (conservative: sweep suppressed, deadlock persists for that shape).
  Documented limitation.
- Language-level chan semantics, `smkchan`/`curscope` surface,
  checker changes — none.
- `rt_close`/explicit-close paths — unchanged; `orphan_close` is
  orthogonal and both flags may coexist.

## Requirements

1. Predicate must be evaluated atomically w.r.t. `s->parked` and
   `s->pending` (under `s->mu`); chan queue surgery runs outside
   `s->mu` (lock order `ch->mu → s->mu` already exists via
   `park_add_scoped` — never take `ch->mu` while holding `s->mu`).
2. `orphan_close` checks must compare `t->scope == ch->owner`, not
   mere flag presence — foreign tasks on the same chan are
   unaffected.
3. Payload hygiene: every dequeued own `SendReq` on a `chan own T`
   reclaims via `drop_elem`; sel `refs` pinning mirrors
   `rt_chan_teardown`/`rt_close` exactly (no use-after-free of
   `RtSel`/`RtTask`).
4. `scope_orphan_check` must be idempotent and cheap when the
   predicate fails: one `s->parked` walk per trigger; triggers are
   rare (own-chan parks, child settles during join).
5. The sweep must not fire during normal operation — predicate
   equality `ownchan_waiters == pending` can only hold when no
   running/child-held pending exists; verify no false positive on
   producer/consumer, select, sleep, and nested-scope programs.

## Acceptance criteria

1. The #414 repro shape (`scope { ch := smkchan(...,curscope());
   go <recv ch>; return/exit }`) completes under `with_timeout` —
   worker observes closed-result, exits, join returns. New test in
   `tests/` wired into `tests/run.sh`.
2. Legitimate sibling communication through scope-owned chans is
   unaffected: `tests/chan_own.oxl` stays green; new positive-control
   test (producer+consumer pair inside one scope) passes.
3. Foreign parties on an escaped scope chan are unaffected: a chan
   ref handed to an outer-scope task still sends/receives normally
   while the owning scope joins (new test or documented probe).
4. `tests/run.sh` fully green; no new warnings.
5. Documented limitation stands: mixed-arm `WK_SEL` orphans and
   foreign-chan orphans may still deadlock — recorded in code
   comment + test notes, not silently.

## Known residual (accepted)

A foreign (non-`s`-pending) task running concurrently can still
deliver real values on an own-chan during the check→flag window;
the orphan then observes `orphan_close` (empty result) where a
raced teardown would have delivered the value microseconds later.
The window is bounded by join-in-progress (pending is monotone
decreasing, no new own-tasks can spawn) and requires an escaped
chan ref plus precisely-timed foreign sends — versus the status
quo, a guaranteed deadlock. Accepted per ADR-0040; flagged for
review.

## Drift

None — spec follows ADR-0040; the surgical-wake refinement
(`orphan_close` flag vs full `rt_chan_teardown`) preserves foreign
semantics the ADR's "reuse teardown" sketch would have broken.

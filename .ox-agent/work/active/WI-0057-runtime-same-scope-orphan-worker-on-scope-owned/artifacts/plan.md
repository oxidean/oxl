# WI-0057 plan — same-scope orphan chan deadlock fix (#414)

Direction: ADR-0040 + specify-stage refinement — join-side orphan
sweep with surgical `orphan_close` early-close (NOT `rt_chan_teardown`,
which would close the chan for foreign parties early).

## Key mechanics verified at plan time

- `RtChan.owner` exists (rt.c:2039); `SelW.ch` back-links arms;
  `s->parked`/`pnext` lists all tasks parked inside scope `s`;
  `park_scope == t->scope` for every parked entry.
- `chan_pop_recv`/`chan_pop_send` already skip dead nodes via
  `park_claim` — stale queue nodes left by a lock-free wake self-clean.
- `rt_task_wake` + `wstate`/`WS_WAKEREQ` machinery absorbs wakes that
  land between `frame_poll` returning `RT_PENDING` and the task
  actually sleeping (rt.c:1101-1110, 1304-1310) — a sweep may safely
  wake the just-registered task.
- Lock order `ch->mu → s->mu` exists (`park_add_scoped` under
  `ch->mu`); sel park holds MULTIPLE chan locks. The sweep must run
  only from contexts holding no chan locks.
- `rt.c` is compiled by cc per-program (scripts/stage0.sh:58,105) —
  NOT a stage0 driver source; no `oxl.c` regen needed.

## Stages

- **S1 — `RtChan.orphan_close` + op checks**
  - Add `volatile int orphan_close` to `struct RtChan` (rt.c:2021).
  - Helper `chan_orphan_hit(ch, t)`: `ch->orphan_close && t &&
    t->scope == ch->owner` (own-tasks only; foreign ops ignore).
  - `rt_recv_poll`: before `chan_park_recv`, if
    `chan_orphan_hit` → `chan_res = 0`, unlock, `RT_READY` (closed-empty
    semantics; do NOT consume `ch->has` — leave deposited values for
    foreign receivers).
  - `rt_send_poll`: extend the `ch->closed` early-return with
    `|| chan_orphan_hit(ch,t)` → silent `RT_READY` + `drop_elem(v)`
    (mirrors closed semantics exactly, including its edge behavior).
  - Thread paths `rt_send`/`rt_recv`: add `chan_orphan_hit` to the
    `ch->closed` checks and to the `cv_wait` while-conditions
    (`!ch->closed && !chan_orphan_hit(...)`) so a broadcast wakes
    own-thread waiters into completion.
  - Select: no per-arm check needed — all-own sels are woken
    explicitly by the sweep; mixed sels suppress the predicate.
  - Gate: compiles clean; existing tests unaffected (flag never set
    without sweep).

- **S1b — SendReq payload ownership decision**
  Mirror `rt_close` exactly: sweep unlinks own `SendReq`s under
  `ch->mu`, drops `sq->v` via `drop_elem`, wakes sender; sender's
  retry hits `chan_orphan_hit` → drops its local `v` again.
  NOTE: this is the same double-drop exposure `rt_close` already has
  for `chan own T` parked senders — verify whether `rt_close`'s path
  actually double-drops (if the woken sender's retry reaches the
  closed-drop). If it does, it's a pre-existing bug; mirror it for
  parity and record a finding rather than inventing divergent
  semantics. If it doesn't (sender resumes elsewhere), copy that
  mechanism.

- **S2 — `scope_orphan_check(RtScope *s)`**
  - Entry gate: `if (!s || s->pending <= 0 || !s->parked) return;`
    (`parked==NULL` ⇒ no suspended children ⇒ predicate can't hold).
  - Under `s->mu`: walk `s->parked` (`pnext`), count own-chan waiters:
    - `WK_RECV`/`WK_SEND`/`WK_TRECV`/`WK_TSEND`: `((RtChan*)
      t->waitobj)->owner == s` → count++.
    - `WK_SEL`: `waitobj` is `RtSel*`; count++ iff `sel->t == t` AND
      every `sel->w[i].ch->owner == s`.
    - `WK_JOIN`/`WK_SLEEP`/others: not counted.
  - Fire iff `count == s->pending` (equality = no running task, no
    child-scope/temp hold, no foreign-chan park can exist).
  - On fire: snapshot `s->chans` pointers under `s->mu`, unlock,
    then per chan (S3 helper). Idempotent: `orphan_close` already
    set → skip flag, still sweep any newly-parked own waiters.
  - Gate: unit-reachable via the repro test.

- **S3 — surgical wake helper `scope_chan_orphan_sweep(RtChan *ch,
  RtScope *s)`**
  Per chan, `ch->mu` held for queue surgery only:
  - `__atomic_store_n(&ch->orphan_close, 1, __ATOMIC_RELEASE)`.
  - `recvq`: unlink nodes with `t->park_scope == s`; per node
    `park_claim` → `park_del` → `chan_res = 0` → collect for wake;
    `task_unref` node ref (mirror `rt_chan_teardown`).
  - `sendq`: unlink `SendReq`s with `sr->t->park_scope == s`;
    `park_claim(sr->t)` → `park_del` → `drop_elem(sr->v)` if set →
    collect wake; `task_unref` + `free(sr)` (mirror teardown).
  - `selq`: unlink `SelW`s whose `sel->t->park_scope == s` AND all
    `sel->w[i].ch->owner == s`; pin `sel->refs` under `ch->mu` like
    teardown; on `park_claim(sel->t)` set `winner = sw->slot`,
    `chan_res = 0`, `sel_arm = sw->slot`, collect wake; `sel_unref`
    per detached node. Later chans find the claim lost → skip wake,
    still unlink+unref stale nodes.
  - Foreign waiters (`park_scope != s`) stay linked.
  - `ch->has`/`ch->val` untouched; `closed` untouched; `cv`
    broadcasts for `trecv` thread waiters (`cv_recv`/`cv_send`).
  - After `ch->mu` unlock: `rt_task_wake` each collected task.
  - Lock-order note: called ONLY with no locks held (S4 sites
    guarantee); never under `s->mu` or any `ch->mu`.

- **S4 — trigger sites**
  - `scope_done` (rt.c:~676): after `pending--` and `s->mu`
    unlock, `if (s->pending > 0) scope_orphan_check(s)` — before the
    existing join wake handling.
  - `rt_scope_join_wait` (~1650): inside the wait loop —
    `while (s->pending > 0) { scope_orphan_check(s); cv_wait; }`
    (re-check after every wake covers late parks).
  - `rt_scope_join_poll` (~1661): after `join_task` registration on
    the `pending > 0` path, before `return RT_PENDING`.
  - Post-park sites (own-chan parks only — zero cost otherwise):
    - `rt_recv_poll`: after final `oxl_mu_unlock`, before
      `return RT_PENDING`: `if (ch->owner == t->scope)
      scope_orphan_check(t->scope)`.
    - `rt_send_poll`: same shape.
    - `rt_select_poll` (sel park path ~2860): after all arm locks
      released, if ANY arm `ch->owner == t->scope` → check once.
    - Thread `rt_send`/`rt_recv`: NO inline hook (they cv_wait under
      `ch->mu`); covered by join/scope_done triggers — documented
      gap for late-parking thread orphans (no regression vs today).
  - Gate: repro deadlocks without S4, passes with it.

- **S5 — tests**
  - `tests/orphan_chan.oxl` (new): #414 repro —
    `scope { ch := smkchan(Kick,0,curscope()); go <recv ch>; }` must
    complete; worker prints a marker. Wire into `tests/run.sh`
    under `with_timeout` (cancel_join.oxl pattern, ~25s) so a
    regression is a loud timeout FAIL.
  - Positive control in same file or `tests/chan_own.oxl`-style:
    producer+consumer pair inside one scope on a scope chan —
    must still pass (no false sweep while a running sibling can
    send).
  - Foreign-waiter control if expressible: chan ref escapes to an
    outer task that keeps it open across inner join — assert outer
    recv still pending-then-served (or document why untestable).
  - `tests/chan_own.oxl`, `tests/cancel_join.oxl`,
    `tests/chanbuf_close.oxl` must stay green unchanged.

- **S6 — full suite + parity**
  `tests/run.sh ./target/oxl` ALL TESTS PASSED. No stage0 regen
  (rt.c is not a driver source). Code-review + verify stages follow
  pipeline.

## Risks / assumptions

- **Predicate false-positive** is THE risk: `pending ==
  ownchan_waiters` must never hold while a running own-task could
  still send. Argument: every `s->parked` entry holds exactly one
  run-hold pending; running tasks, child-scope holds, temp/orphan
  holds, sleepers, and foreign-chan waiters all keep
  `ownchan_waiters < pending`. Plan-stage verification: audit every
  `pending++` site (rt.c:850,995,1025,1339,1761,1834) confirms none
  is simultaneously a parked own-chan waiter.
- **Self-wake of the just-parked task** at post-park trigger sites:
  handled by `WS_WAKEREQ` machinery — verify in implementation.
- **SendReq double-drop**: mirrors `rt_close` semantics (S1b) —
  pre-existing edge, not introduced here.
- **Residual race** (declared in spec): running foreign sender in
  the check→flag window — accepted, bounded by monotone pending.
- **Thread-parked orphans**: covered only via join/scope_done
  triggers; a thread task that parks post-join-entry with no later
  settle may still deadlock — same as today, documented.
- **Mixed-arm WK_SEL orphans**: suppress predicate → still
  deadlock — documented limitation per spec.

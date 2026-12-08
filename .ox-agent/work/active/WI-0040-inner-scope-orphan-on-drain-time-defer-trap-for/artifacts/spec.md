---
covers:
  - runtime/rt.c
  - runtime/rt.mjs
  - tests/defer_trap.oxl
---

# WI-0040 spec — inner-scope orphan on drain-time defer trap (issue #321)

Direction: **ADR-0025** — completes the drain-parity arc's settle
semantics: `task_release_frame` walks `cur_scope` on every exit.

## 1. Problem

A frame task parked inside an *inner* scope (`fr->cur_scope` deeper
than `t->scope`), cancelled-after-start, whose *drain-time* defer
traps, leaves the inner scope unmarked:

- The cancel-drain restores `tls_scope = t->scope`, so the defer's
  `rt_trap` marks only from `t->scope` upward — the abandoned inner
  chain below it is never orphan-marked.
- `task_release_frame(t, trapped)` then skips the `fr->cur_scope`
  orphan walk because `trapped` is set — the walk is exactly what
  would have orphan-marked that inner scope.
- Result: the inner scope's teardown never runs — its chans never
  close, and in rt.c the scope's frame memory is released while
  children may still reference it.

The `!trapped` guard dates from when only a *live-stack* trap could
set the flag — such a trap genuinely marks `cur_scope`'s whole chain,
making the release walk redundant. Drain-time defer traps (#304's
guarded drains, #312's external arm) broke that invariant: they mark
from `t->scope`, not from the frame's innermost scope.

## 2. Change surface

| site | change |
|---|---|
| rt.c `task_release_frame` | drop the `!trapped` gate; walk `fr->cur_scope` on every exit; stop the walk at a `dead` scope (rt_trap's contiguous walk already covered it — its mutex is gone) |
| rt.mjs `task_release_frame` | identical: `t.is_frame` gate only; `if (x.dead \|\| x.orphan) break` |
| tests/defer_trap.oxl | third scope: root task parked inside an inner scope, cancelled-after-start, drain-time boom() trap — exercises the release walk on the external-task path both lanes |

## 3. Contract

- `task_release_frame` walks `fr->cur_scope` → `t->scope` on every
  settle, whatever the `trapped` flag.
- The C walk pins `link_mu` before touching `x->mu`: teardown unlinks
  under `link_mu` before `oxl_mu_destroy`, so under `link_mu` a still-
  linked (or never-linked, not-yet-`dead`) scope's mutex is provably
  alive; an unlinked `dead` scope ends the walk untouched.
- `dead` or already-`orphan` under `x->mu` ends the walk: rt_trap's
  mark is contiguous from trap-time `tls_scope` to `t->scope` and only
  the owning task's walks set `orphan` (a foreign trap stops at its
  own `t->scope`, unmarked by the `x!=t->scope` guard) — so an armed
  scope means everything above it was already handled. Re-marking a
  live orphan would double the owner `task_ref` that
  `scope_orphan_free` drops exactly once → task+frame leak.
- Dead-at-entry teardown remains inline (`pending==0` → teardown);
  live orphans keep the frame hold their last child drops.

## 4. Acceptance

- [x] C probe (`tests/probes/inner_scope_orphan.c`, `rt.c` internals): trapped settle
  orphan-marks + tears down a pending==0 inner scope; a pending>0
  inner stays a live orphan holding the frame; an already-dead
  `cur_scope` ends the walk without touching its destroyed mutex;
  clean-exit (`trapped=0`) behaviour unchanged; a two-deep chain
  orphans fully; an already-armed live orphan is skipped WITHOUT a
  second owner `task_ref` (holds stays at exactly the rt_trap hold);
  a dead-but-still-linked scope is skipped by the under-`x->mu`
  recheck; a never-linked live scope (`parent==NULL`) still orphans
  + tears down. Unpatched rt.c fails the first assert; the first
  (re-marking) draft fails the armed-orphan assert.
- [x] JS probe (`tests/probes/inner_scope_orphan.mjs`, real `drain()`→`settle_skipped`
  external path via `rt_run_root`): inner orphan-marked + torn down;
  marker defer still runs after the drain-trap; external settle
  returns trapped. Unpatched rt.mjs fails the orphan checks.
- [x] `tests/defer_trap.oxl` green on llvm + js lanes (markers +
  `escaped top scope` exit).

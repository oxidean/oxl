# WI-0040 implementation log

- `runtime/rt.c task_release_frame`: `if (t->is_frame && !trapped)` →
  `if (t->is_frame)`; the walk is pinned by `link_mu` (teardown
  unlinks under `link_mu` before `oxl_mu_destroy`, so under `link_mu`
  a still-linked — or never-linked not-yet-dead — scope's mutex is
  provably alive; `!x->parent && x->dead` ends the walk untouched),
  then `x->dead || x->orphan` is rechecked under `x->mu`. `(void)
  trapped;` keeps the signature — callers still pass the flag for
  trapped_result/settle accounting.
- `runtime/rt.mjs task_release_frame`: same — `if (t.is_frame)` +
  `if (x.dead || x.orphan) break`.

## Review iteration (spec + defects subagent reviews)

Both reviewers independently flagged the first draft's
`if (x->dead) break` + unconditional re-mark:

1. **Double owner hold (C-only, HIGH)**: rt_trap-armed live orphans
   re-marked by the release walk take a second `task_ref(t)` while
   `scope_orphan_free` drops exactly one → task+frame leak. Fix:
   `x->orphan` ends the walk — `orphan` is set only by the owning
   task's own contiguous walks (a foreign rt_trap stops at its
   `t->scope`, unmarked by the `x!=t->scope` guard).
2. **Check-then-act on a destroyed mutex (C, latent UB)**: a
   concurrently-draining orphan can pass unlink→`mu_destroy` between
   the lock-free `dead` read and `oxl_mu_lock`. Fix: the `link_mu`
   pin + under-`x->mu` recheck above — the same protocol
   `scope_cancel_tree`/`rt_scope_enter` use.
3. **Weak test (both)**: the new defer_trap scope's teardown is
   unobservable from `.oxl` (cancel_tree already wakes the cancelled
   tree). Fix: probes committed under `tests/probes/` as durable
   evidence (not wired into run.sh — they drive runtime internals).
- `tests/defer_trap.oxl`: third scope — defers + `spawn trapper()` at
  main's top level bind it to the base scope; main then parks on a
  `select` inside `scope {}`. The cancel wakes the root task out of
  `rt_run_root`'s poll loop (external path — the arm that propagates
  the drain-trap flag), boom() traps mid-drain, `main drained` still
  prints, exit is `trap 3 escaped top scope` (abort — nonzero as
  l2_trap/l3_trap require).

## Verification

C probe (`tests/probes/inner_scope_orphan.c`, `#include "../../runtime/rt.c"`, stack-fabricated
scopes/tasks driving `task_release_frame` directly):

- case 1 drain-trap orphan: `inner.orphan && inner.dead` — PASS
  patched; unpatched asserts (`inner.orphan == 1` fails).
- case 2 live orphan: pending>0 inner stays `dead==0`, task `holds==1`
  (run ref dropped, orphan hold remains); a later `scope_done` drains
  it — PASS.
- case 3 dead-scope skip: pre-torn-down `cur_scope` returns without
  touching its destroyed mutex — PASS.
- case 4 clean-exit walk unchanged — PASS.
- case 5 two-deep chain orphans fully — PASS.

Node probe (`tests/probes/inner_scope_orphan.mjs`, real `drain()`→`settle_skipped` path —
task parked via `rt_recv_poll`, cancelled via `rt_scope_cancel`,
external arm via `rt_run_root`):

- marker defer ran after drain-trap — ok
- inner orphan-marked / torn down — PASS patched; FAIL unpatched
- external settle returns trapped (rc=1) — ok

Lane tests: `target/oxl build tests/defer_trap.oxl` (stage0 seed on
patched rt.c) → `post-cancel defer ran`, `post-trap defer ran`,
`joined`, `main drained`, `trap 3 escaped top scope`, abort exit —
green. `target/oxl run --target js tests/defer_trap.oxl` (resolves the
worktree's `runtime/rt.mjs` via `runtime_dir(argv0/entry)`) → same
markers — green.

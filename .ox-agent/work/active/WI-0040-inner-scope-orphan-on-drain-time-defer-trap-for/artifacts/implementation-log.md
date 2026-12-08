# WI-0040 implementation log

- `runtime/rt.c task_release_frame`: `if (t->is_frame && !trapped)` →
  `if (t->is_frame)`; loop guard `if (x->dead) break;` before
  `oxl_mu_lock(&x->mu)` (a torn-down scope's mutex is destroyed — the
  check is a lock-free read on stable frame memory, same thread as the
  teardown). `(void)trapped;` keeps the signature — callers still pass
  the flag for the trapped_result/settle accounting.
- `runtime/rt.mjs task_release_frame`: same — `if (t.is_frame)` +
  `if (x.dead) break`.
- `tests/defer_trap.oxl`: third scope — defers + `spawn trapper()` at
  main's top level bind it to the base scope; main then parks on a
  `select` inside `scope {}`. The cancel wakes the root task out of
  `rt_run_root`'s poll loop (external path — the arm that propagates
  the drain-trap flag), boom() traps mid-drain, `main drained` still
  prints, exit is `trap 3 escaped top scope` (abort — nonzero as
  l2_trap/l3_trap require).

## Verification

C probe (`wi0040-probe.c`, `#include "runtime/rt.c"`, stack-fabricated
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

Node probe (`wi0040-probe.mjs`, real `drain()`→`settle_skipped` path —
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

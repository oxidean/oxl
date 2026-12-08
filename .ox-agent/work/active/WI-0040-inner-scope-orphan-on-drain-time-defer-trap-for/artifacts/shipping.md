# WI-0040 shipping

- Scope: `runtime/rt.c`, `runtime/rt.mjs`, `tests/defer_trap.oxl` —
  two localized runtime edits + one test scope. No ABI/API change.
- Issue: closes oxl#321 (cancelled frame parked in an inner scope +
  drain-time trapping defer leaves the inner scope unmarked).
- Verification: probe-verified on patched vs unpatched runtimes —
  `wi0040-probe.c` (5 cases on `task_release_frame` internals) and
  `wi0040-probe.mjs` (4 checks through `drain()`→`settle_skipped` on
  the external-task arm); `defer_trap` green on llvm + js lanes; CI
  build-test matrix is the gate.
- Rollback: revert the commit; runtime-only, no state.

## Notes

- The probes stay in the worktree (same convention as WI-0039's
  `wi0039-probe.mjs`) — the durable regression surface is the
  defer_trap scope, since the zombie-scope leak is only directly
  observable through runtime internals (flag state / teardown), not
  single-tree `.oxl` behavior: `scope_cancel_tree` already wakes the
  inner scope's children; what the missing mark skipped was the
  orphan drain (teardown → chans close), which only a waiter parked
  on the inner scope's chan *outside* the cancelled tree could see —
  and no such scope exists under a cancelled root.

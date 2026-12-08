# WI-0040 shipping

- Scope: `runtime/rt.c`, `runtime/rt.mjs`, `tests/defer_trap.oxl` —
  two localized runtime edits + one test scope. No ABI/API change.
- Issue: closes oxl#321 (cancelled frame parked in an inner scope +
  drain-time trapping defer leaves the inner scope unmarked).
- Verification: probe-verified on patched vs unpatched runtimes —
  `tests/probes/inner_scope_orphan.c` (8 cases on
  `task_release_frame` internals, committed) and
  `tests/probes/inner_scope_orphan.mjs` (4 checks through
  `drain()`→`settle_skipped` on the external-task arm, committed);
  `defer_trap` green on llvm + js lanes; CI build-test matrix is the
  gate.
- Rollback: revert the commit; runtime-only, no state.

## Notes

- The probes live in `tests/probes/` (not wired into `run.sh` — they
  drive runtime internals, not emitted programs): the zombie-scope
  leak is only directly observable through flag state / teardown, not
  single-tree `.oxl` behavior — `scope_cancel_tree` already wakes the
  inner scope's children; what the missing mark skipped was the
  orphan drain (teardown → chans close), which only a waiter parked
  on the inner scope's chan *outside* the cancelled tree could see —
  and no such scope exists under a cancelled root. The defer_trap
  scope exercises the path end-to-end as the compile+run surface.

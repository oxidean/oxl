# WI-0036 implementation log

## Changes

- `runtime/rt.mjs`: new `task_defers_drain_guarded(t)` — loops
  `while (t.defers)`: re-restore `tls_task`/`tls_scope`, drain under
  try/catch swallowing `__oxl_unwind`/`__oxl_trap` (marks trapped),
  rethrows `__oxl_fatal` and genuine JS faults. Mirrors rt.c's
  setjmp-reentry drain (ADR-0021).
- `settle_common`: `trapped |= task_defers_drain_guarded(t)` — run_task
  parity (its setjmp marks trapped on drain-traps too).
- `settle_skipped`: inline try/catch replaced with the guarded call —
  fixes the drop-remaining-defers variant; still settles
  `task_release_frame(t, 0)` (worker() cancel-drain parity).
- `tests/defer_trap.oxl` (new): spawned task, body `assert(false)` +
  LIFO `defer boom()` (assert(false)) + earlier `defer println` —
  asserts the drain-trap settles and surviving defers run.
- `tests/run.sh`: `defer_trap` added to native trap block (with marker
  grep), llvm l2_trap, llvm l3_trap, and js_trap lists.

## Verification (real runs)

| lane | command | result |
|---|---|---|
| js (broken rt.mjs) | `node dt.mjs` | exit 1, uncaught `{__oxl_trap:3}` at rt.mjs:894, NO markers — reproduces #304 |
| js (fixed rt.mjs) | `node dt.mjs` | `post-trap defer ran` → `joined` → `trap 3 escaped top scope`, exit 1 |
| native | `./dt_native` | same three markers, SIGABRT exit 134 — identical contract |

## Notes

- The emit copies `runtime/rt.mjs` beside `-o` output only when absent;
  after editing rt.mjs, recopy it next to the bundle before rerunning.
- `oxl-self` in a sibling checkout's target/ suffices for `--target js`
  emits (rt.mjs resolves via the entry file's tree, not the binary's).

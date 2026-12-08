# WI-0036 plan — guarded settle drain in rt.mjs (issue #304)

Single implementation stage (bounded, one file + test).

## Stage 1 — rt.mjs guarded drain + regression test

1. `runtime/rt.mjs`: add `task_defers_drain_guarded(t)` per spec §3;
   `settle_common` calls `trapped |= task_defers_drain_guarded(t)`;
   `settle_skipped` replaces its inline try/catch with the helper (still
   `task_release_frame(t, 0)`).
2. `tests/defer_trap.oxl` (new): task with `defer boom()` +
   `assert(false)` body + an earlier surviving defer; run under
   `oxl run --target js` — fixed lane prints `escaped top scope`,
   non-zero exit.
3. `tests/run.sh`: add `defer_trap` to the native trap list, llvm l2_trap
   list, and js_trap list.
4. Verify: emit+run the test through `target/oxl run --target js`
   (rt.mjs copied at emit — no toolchain rebuild); also run the C lane
   binary to confirm parity.

## Verification

- `with_timeout 30 node defer_trap.mjs` → non-zero + `escaped top scope`.
- Re-run with the un-fixed rt.mjs → non-zero WITHOUT the marker (proves
  the test catches the bug).
- Existing js corpus (`defer_order`, `orphan_join`, `select_cancel`,
  `cancel_join`) still green.

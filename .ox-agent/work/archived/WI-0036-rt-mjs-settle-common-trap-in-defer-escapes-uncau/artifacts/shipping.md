# WI-0036 shipping notes — rt.mjs settle drain parity (issue #304)

## Ship contents

- `runtime/rt.mjs` — guarded drain loop in `settle_common`/`settle_skipped`
- `tests/defer_trap.oxl` — regression test (all trap lanes)
- `tests/run.sh` — trap-list registration (native block + l2 + l3 + js)

## Rollout evidence

- js lane: `node defer_trap.mjs` → `post-trap defer ran`, `joined`,
  `trap 3 escaped top scope`, exit 1 (broken rt.mjs: uncaught, no
  markers)
- native: `./defer_trap` → same markers, SIGABRT (trap contract)
- existing corpus: `defer_order`, `orphan_join`, `select_cancel` green
  on `--target js`

## Rollback

Revert the PR — rt.mjs is data copied at emit, no snapshot regen
needed; removing `defer_trap` from run.sh restores prior coverage.

## Closes

oxidean/oxl#304

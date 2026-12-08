# WI-0037 shipping notes — quic_conn_test wall budgets (issue #305)

## Ship contents

- `tests/quic_conn_test.oxl` — `DRV_WAIT_MS = 20000` const for all
  `drive_wait` budgets; `drive_until` bounded loop before both
  `established` asserts.

## Rollout evidence

- `target/oxl-self test tests/quic_conn_test.oxl` — 13/13 pass on a
  fresh in-worktree toolchain (handshake + coalesced both drive
  through `drive_until`).

## Rollback

Revert the PR — test-only change, no runtime surface.

## Closes

oxidean/oxl#305

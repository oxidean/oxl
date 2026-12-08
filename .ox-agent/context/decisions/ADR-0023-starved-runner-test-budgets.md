# ADR-0023 — starved-runner test budgets: shared wall-clock deadlines everywhere

## Status

Accepted — extends ADR-0022.

## Context

ADR-0022 fixed `quic_conn_test`'s 4s `drive_wait` budgets with a shared
`DRV_WAIT_MS` constant and predicate-driven `drive_until` waits
(oxl#305). The same starvation class kept surfacing in adjacent test
surfaces:

- `h3_conn_test` still carried literal `4000` budgets plus retry loops
  bounded at ~20s of cumulative 1s inner waits (oxl#314).
- `tests/run.sh`'s relserve port capture bounded python's cold start at
  a fixed 2s and proceeded silently with an empty port when it lapsed
  (oxl#315).

## Decision

- Any wait that exists only to let an async worker (TLS driver, helper
  process) post a result gets a **shared wall-clock deadline sized for
  starved shared runners (~20–30s)**, not a tuned per-site constant.
- In `.oxl` tests: the `DRV_WAIT_MS` + `drive_until(pred)` pattern from
  ADR-0022; waits return the instant the predicate holds so the
  headroom costs nothing on fast runners.
- In shell helpers: a `SECONDS`-bounded deadline loop that **fails
  loudly** when the awaited artifact never materializes — never proceed
  with an empty/defaulted value into the assertion.
- Retry-loop schedules that exist solely to stretch a too-small wait
  are deleted in favour of the predicate wait.

## Consequences

- `h3_conn_test` and relserve stop watchdog-failing on starved runners;
  new flake sites get the same one-pattern fix.
- Driver-stop guards (`stop_drv` before asserts) stay — a driver left
  parked still pins the shutdown join.

# WI-0038 shipping

- Scope: `tests/h3_conn_test.oxl`, `tests/run.sh` — test-only, no
  runtime/compiler surface.
- Issues: closes oxl#314 (h3 drive_wait budgets), oxl#315 (relserve
  2s startup budget).
- Verification: local `oxl test` pass + `bash -n`; real proof is the
  windows/macos CI legs going green (the starved-runner class).
- Rollback: revert the two commits; no state, no migrations.

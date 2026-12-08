# WI-0038 implementation log

- `h3_conn_test.oxl`: `DRV_WAIT_MS = 20000` (`let`) + `drive_until` helper +
  `conn_established`/`hs_rx_armed`/`out_staged` predicates added at file
  scope (mirrors quic_conn_test's ADR-0022 shape; h3 keeps its
  `q.d.running()` driver-liveness guard).
- Collapsed wt0/wt1/wt2 retry loops into `drive_until` calls; remaining
  literal `4000` at the post-flight pump → `DRV_WAIT_MS`. `stop_drv`
  guards before asserts preserved.
- `run.sh`: relserve port capture → `SECONDS + 30` deadline loop; on
  lapse prints `FAIL relserve port never materialized after 30s`, kills
  the helper, `exit 1` (was: silent empty port → downstream URL error).
- Verified: `oxl test tests/h3_conn_test.oxl` — all `test_h3_*` ok on
  the sibling-built `oxl-self` (main worktree's binary is stale);
  `bash -n tests/run.sh` clean.

# WI-0038 plan

1. `tests/h3_conn_test.oxl` — add `DRV_WAIT_MS`, `drive_until`, three
   named predicates; collapse wt0/wt1/wt2 retry loops into `drive_until`
   calls; replace the remaining literal `4000` with the const.
2. `tests/run.sh` — relserve port capture → 30s `SECONDS` deadline with
   loud failure.
3. Verify: `oxl test tests/h3_conn_test.oxl` green locally; `bash -n`.
4. Artifacts: ADR-0023 + spec/plan/implementation-log/shipping; WI state
   intake → shipping.

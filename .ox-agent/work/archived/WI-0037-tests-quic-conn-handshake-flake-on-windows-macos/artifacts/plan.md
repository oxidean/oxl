# WI-0037 plan — quic_conn_test wall-budget sizing (issue #305)

Single implementation stage (test-only).

## Stage 1 — budget const + drive_until helper

1. `tests/quic_conn_test.oxl`: declare `DRV_WAIT_MS` near the top with a
   comment (wall-clock budget for the async TLS driver on starved
   runners); replace every literal `4000` third arg with it.
2. Add `drive_until(q, now, ms)` helper: loops `drive_wait(q, now,
   DRV_WAIT_MS)` while `!quic.established(q) && now_ms() < deadline`.
3. Replace the final wait before each `established` assert (~line 242
   and ~467-468) with `drive_until(q, now, DRV_WAIT_MS)`.
4. Verify: run the test binary locally — must pass with unchanged
   output; confirm no literal `4000` budgets remain.

## Verification

- `tests__quic_conn_test` binary green locally under `with_timeout 120`.
- `grep -n '4000' tests/quic_conn_test.oxl` → zero hits.
- Code review: worst-case dead-driver runtime stays bounded.

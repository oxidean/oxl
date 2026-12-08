# WI-0038 brainstorm — test budget flakes (#314, #315)

## Options

- **A — extend ADR-0022's pattern (chosen).** `DRV_WAIT_MS` +
  `drive_until(pred)` in h3_conn_test; `SECONDS` deadline + loud fail
  in run.sh. One proven pattern, already reviewed in #311.
- B — env-scaled budgets (`OXL_TEST_SLOW=1` multiplier). More knobs,
  same class keeps recurring wherever a literal slips in; rejected —
  a large shared constant costs nothing because waits return early.
- C — test-level retries in run.sh (re-run the whole binary on flake).
  Masks real broken-handshake failures behind a second pass and doubles
  worst-case leg time; rejected.

## Decision

Option A, codified as ADR-0023.

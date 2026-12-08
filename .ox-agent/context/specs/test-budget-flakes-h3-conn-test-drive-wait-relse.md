---
covers:
  - tests/h3_conn_test.oxl
  - tests/run.sh
---

# WI-0038 spec — test budget flakes: h3_conn_test + relserve (issues #314, #315)

Direction: **ADR-0023** — extends ADR-0022's shared-budget pattern to the
two remaining starvation sites.

## 1. Problem

Two independent sites flake on starved windows/macos runners:

- `tests/h3_conn_test.oxl` — literal `4000`ms `drive_wait` budgets at
  ~lines 118, 148, 191, 197; retry loops at 123/156/200 bound the
  extension at ~20 iterations of `1000`ms inner waits keyed to the
  scripted `now` clock (oxl#314).
- `tests/run.sh` ~4573 — the relserve port capture loops `sleep 0.2`
  ten times (2s budget) then reads `$scratch/relserve.port` possibly
  empty, failing downstream with `cannot resolve latest release at
  http://127.0.0.1:/releases/latest` (missing port) (oxl#315).

## 2. Change surface

| file | change |
|---|---|
| `tests/h3_conn_test.oxl` | `DRV_WAIT_MS := 20000` const; `drive_until(q, now, ms, pred)` helper; `conn_established`/`hs_rx_armed`/`out_staged` predicates; the three retry loops collapse to `drive_until` calls; remaining literal `4000`s → `DRV_WAIT_MS` |
| `tests/run.sh` | relserve wait → `SECONDS`-bounded 30s deadline loop; loud `FAIL` + `kill` + `exit 1` when the port file never materializes |

## 3. Contract

- `drive_until` mirrors quic_conn_test's helper: deadline from
  `now_ms()`, continue-while `!pred(q)` and the driver can still post
  (`q.d != nil && q.d.running()` — h3's existing guard), `now` passed
  unchanged (virtual protocol time).
- `stop_drv` guards before each affected `testing.expect` are preserved.
- run.sh: `rel_deadline = SECONDS + 30`; loop while port file is
  non-existent-or-empty and `SECONDS < rel_deadline`; on lapse, print a
  `FAIL` naming the site, kill the helper, `exit 1`.

## 4. Acceptance

- [x] `oxl test tests/h3_conn_test.oxl` passes locally (all `test_h3_*` ok).
- [x] `bash -n tests/run.sh` clean.
- [ ] No literal `4000` budgets or `wt*` retry loops remain in h3_conn_test.
- [ ] CI legs green on windows/macos (the class this fixes).

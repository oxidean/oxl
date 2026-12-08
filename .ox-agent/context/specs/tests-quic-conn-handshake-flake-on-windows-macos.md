---
covers:
  - tests/quic_conn_test.oxl
  - tests/run.sh
---

# WI-0037 spec — quic_conn_test wall-budget sizing (issue #305)

Direction: **ADR-0022** — shared budget const + bounded drive-until loop.

## 1. Problem

All 10 `drive_wait(q, now, 4000)` sites give the async TLS driver a 4s
wall-clock window per wait. Starved windows/macos runners exceed it; the
lapsed `next_wait` returns nil, and the conn isn't `established` when the
asserts at lines 244/469 run.

## 2. Change surface

| file | change |
|---|---|
| `tests/quic_conn_test.oxl` | new `DRV_WAIT_MS` const; every literal `4000` budget → `DRV_WAIT_MS`; new `drive_until` helper; final wait before each `established` assert loops until established-or-deadline |
| `tests/run.sh` | no change — `with_timeout 120` already bounds the binary |

## 3. Contract

- `DRV_WAIT_MS := 20000` — declared once at file scope; every `drive_wait`
  third arg uses it. Comment states it is wall-clock ms for the async driver,
  sized for starved shared runners, not protocol time.
- `drive_until(q, now, ms)`: loops `drive_wait(q, now, DRV_WAIT_MS slice)`
  while `!quic.established(q)` and `now_ms() < deadline`; returns q. Used
  for the last wait before each `testing.expect(quic.established(q), …)`
  (currently lines ~242 and ~467-468).
- `now` threading: helper passes the caller's virtual `now` unchanged —
  virtual protocol time is the test's scripted timeline, never wall time.

## 4. Acceptance

- [ ] `QUIC conn` test passes locally (unchanged behavior on a fast runner).
- [ ] No literal `4000` budgets remain; all driver waits share the const.
- [ ] The two `established` asserts are preceded by the bounded loop.
- [ ] Worst-case runtime with a dead driver stays under `with_timeout 120`
      (bounded per-wait × site count).

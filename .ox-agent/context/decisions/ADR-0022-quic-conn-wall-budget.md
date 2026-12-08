# ADR-0022: quic_conn_test waits on wall-clock budgets sized for shared CI runners

Status: accepted (WI-0037, issue #305)

## Context

`tests/quic_conn_test.oxl` drives a scripted QUIC handshake: `now` is a
virtual protocol clock, while `drive_wait`'s third arg is a real-time budget
for the TLS driver's async event queue (`next_wait` → `select` + `timeout`).
Every site passed 4000ms. On starved `windows-latest`/`macos-latest` shared
runners the driver task exceeds that and the conn never reaches
`quic.established` before the asserts (lines 244, 469) — three observed CI
flakes on unrelated diffs in one day.

## Decision

1. Package-level `DRV_WAIT_MS = 20000` replaces every literal `4000` — one
   knob for all driver-wait budgets in the file.
2. A test-local `drive_until(q, now, ms)` helper loops `drive_wait` until
   `quic.established(q)` or a wall-clock deadline (`now_ms()`), and is used
   for the final wait before each `established` assert.
3. `tests/run.sh`'s `with_timeout 120` for the binary is unchanged.

## Rationale

- The wait is event-driven (`select`+`timeout` returns the moment the driver
  posts) — a generous budget costs nothing on healthy runs; it only bounds
  genuinely stuck drivers.
- `drive_until` bounds the actual flaky predicate — "established or
  deadline" — rather than a fixed number of waits; lapsed intermediate waits
  already self-heal because events queue on `d.out`.
- A flat const beats env-scaling: CI needs no new variable, and local runs
  get the same headroom instead of reproducing the flake by default.
- 20000ms per wait × the two-terminal-wait shape stays far under the 120s
  watchdog; a dead driver still fails, just on the test's own terms.

## Consequences

- Flake window closes for loaded/virtualized runners; ubuntu unaffected.
- Worst-case a dead driver burns the deadline at two assert sites — bounded,
  and the watchdog still backstops a true hang.
- No production code changes; test-only.

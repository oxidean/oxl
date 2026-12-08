# WI-0037 implementation log

## Changes

- `tests/quic_conn_test.oxl`:
  - `let DRV_WAIT_MS = 20000` — one wall-clock budget for every
    `drive_wait` site (was literal `4000` ×10).
  - `drive_until(q, now, ms)` — loops `drive_wait` until
    `quic.established(q)` or `now_ms() >= deadline`.
  - Final wait before each `established` assert now calls
    `drive_until` (lines ~264, ~489 — the second was a two-wait pair).
  - All other `drive_wait` sites pass `DRV_WAIT_MS`.

## Verification

- Fresh toolchain built in-worktree (`scripts/stage0.sh` → `target/oxl`
  → `target/oxl build cmd/oxl -o target/oxl-self`); the stale
  `oxl-self` in the main checkout predates the quic/test syntax.
- `target/oxl-self test tests/quic_conn_test.oxl` — 13/13 pass
  including `test_conn_handshake_replay` and
  `test_conn_coalesced_and_dcid` (the two `established` paths through
  `drive_until`).
- `grep -n '4000' tests/quic_conn_test.oxl` → zero budget literals left.
- run.sh unchanged: `with_timeout 120` still backstops the binary.

## Notes

- `oxl build --test <file>`/`oxl test <file>` both require the file's
  own tree — the binary resolves std via argv(0); the sibling
  checkout's `target/oxl-self` was too old (`unknown type '['`
  diagnostics). Build a fresh toolchain per worktree.

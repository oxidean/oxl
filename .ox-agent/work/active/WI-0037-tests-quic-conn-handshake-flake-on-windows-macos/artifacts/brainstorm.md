# WI-0037 brainstorm — quic_conn handshake flake on windows/macos (issue #305)

## Problem restated

`drive_wait(q, now, tmo)` waits up to `tmo` wall-ms for the async TLS driver's
next event (`next_wait` → `select{recv(out), timeout(ms)}`). All 10 sites in
tests/quic_conn_test.oxl pass tmo=4000. On starved windows/macos runners the
driver's post lands after the lapse: `next_wait` returns nil, `drive()` runs
without the event, and `quic.established(q)` is still false at the assert
(lines 244, 469). The ~120s before FAIL is the run.sh:589 `with_timeout 120`
watchdog.

Key mechanic: a lapsed wait does NOT lose the event — it stays queued on
`d.out` for the next `recv` — so only the LAST wait before an assert bounds
the flake window; intermediate misses self-heal at the next call.

## Options

**A. Flat budget bump.** All `, 4000)` → a shared const (e.g. 20000).
- Pros: one-line-per-site, zero machinery; waits are event-driven so a fat
  budget costs nothing when healthy.
- Cons: a genuinely-dead driver costs 10 × budget before the watchdog; still
  bounds each window by a fixed guess rather than the actual condition.

**B. drive-until-established helper at the assert sites.** A test-local
`drive_until(q, now, wall_ms)` looping `drive_wait(q, now, slice)` until
`quic.established(q)` or `now_ms() > deadline`; used before both `established`
asserts. Intermediate sites keep their per-wait budget (misses queue).
- Pros: bounds the actual flaky thing — "established or deadline" — instead of
  a guessed per-wait count; early-exits the moment the driver lands.
- Cons: only covers `established` asserts; other driver-dependent asserts
  (e.g. line 168-169 hs keys armed) keep their single-wait window.

**C. Env-scaled budget** (`OXL_TEST_TMO_MS` read via os.getenv, default 4000,
CI sets higher).
- Cons: env plumbing for a test-local timing knob; CI workflows must learn a
  new variable; local repro stays fragile-by-default. Rejected.

**D. run.sh retry on non-linux.** Re-run the binary once on failure under
windows/macos.
- Cons: retries all 10 tests to mask one timing assumption; a real hang
  doubles CI burn; hides the boundary instead of fixing it. Rejected.

## Recommendation: A + B combined

- Package-level const `DRV_WAIT_MS = 20000` replacing every literal 4000 —
  covers every driver-dependent assert, not just `established`.
- `drive_until(q, now, ms)` looped helper at the two `established` assert
  sites — early-exits on the real condition within the same budget, so a
  slow-but-alive driver is bounded by the deadline rather than a wait count.
- Leave the run.sh `with_timeout 120` unchanged: worst-case cost on a dead
  driver stays ~2 test bodies of budgeted waits well under it.

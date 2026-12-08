---
covers:
  - runtime/rt.mjs
  - tests/defer_trap.oxl
---

# WI-0039 spec — rt.mjs drain parity follow-ups (issues #312, #313)

Direction: **ADR-0024** — completes ADR-0021's JS-lane drain parity.

## 1. Problem

- **#313** `rt_defer_drain_to(mark)` snapshots the defer head into
  `hp` and only writes `tls_task.defers = mark`/`tls_defers = mark`
  after the loop. A trap mid-drain leaves already-run defers on the
  slot; the settle drain (#310's guard) then re-runs them — rt.c pops
  each node off `*hp` before `fp()` (rt.c ~691-700).
- **#312** `settle_skipped` settles with `task_release_frame(t, 0)` —
  the drain-trap is dropped for external tasks too, so a nested
  `rt_run_root` task cancelled-after-start with a trapping defer
  resolves exit 0 where C returns 1 via `trapped_result`.

## 2. Change surface

| site | change |
|---|---|
| `rt_defer_drain_to` | re-read `defer_head()` each iteration and pop onto the live slot before `fp()` — C's `*hp = d->next` ordering |
| `settle_skipped` | `const drained = task_defers_drain_guarded(t)`; `task_release_frame(t, t.external ? drained : 0)` |

## 3. Contract

- Pop-before-run in drain_to: after the fix, a trapping `fp()` leaves
  the slot pointing at the first un-run defer (or mark), never at an
  already-run node; a defer pushed mid-drain lands on the head and is
  drained too (C semantics — head is re-read per iteration).
- settle_skipped: pool tasks (`!t.external`) still settle 0 — worker()
  cancel-drain parity; external tasks settle the drain flag which
  `rt_run_root` returns as `trapped_result ? 1 : 0`.
- No change to trap/unwind classification in the guard.

## 4. Acceptance

- [ ] `tests/defer_trap.oxl` still green on the js lane (and the
  drain_to path it exercises pops incrementally).
- [ ] Nested-`rt_run_root` cancel-after-start + trapping defer exits 1
  (probe or extended defer_trap case).
- [ ] Existing js corpus (`defer_order`, `orphan_join`, `select_cancel`)
  unchanged.

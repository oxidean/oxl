# WI-0058 discovery — #416 scope-cursor hardening leftovers

Two non-blocking review leftovers from #396:

## 1. `rt_scope_finish` pending re-check (rt.c:1671)

Assumes join already ran; never re-checks `s->pending`. Every
current caller pairs it with join_poll/join_wait, but a future path
attaching a child between join and finish silently orphans it.
Fix: assert `s->pending == 0` under mu (debug) or document the
invariant loudly. Check all callers: join_scope (~1629),
rt_scope_join_named (798), return-drain paths.

## 2. `alloc_in` arena races (rt.c:131-165)

- `s->arena_cap = ARENA_CAP` (line ~152) is a PLAIN store inside
  s->mu, but readers at ~159/164 use `__atomic_load_n(...,ACQUIRE)`
  — formal data race on weakly-ordered targets (ARM!). Fix: make
  the store atomic release (or fold into the arena_buf release
  store's publication).
- `__sync_fetch_and_add(&s->arena_off, total)` (~162) claims `total`
  whenever `aoff + total <= acap` was true for SOME reader — but
  the fetch-and-add itself can overshoot: two racers both pass the
  pre-check, second claim pushes off past cap; the post-check at
  ~164 catches it and falls to heap, but `arena_off` stays
  inflated → ALL subsequent allocs fail the cap check → silent
  permanent heap fallback for that scope's arena. Fix: clamp the
  claim (CAS loop or fetch-add then compensate) or accept overshoot
  but reset/reuse.

## Tests

runtime unit tests; ARM/TSAN relevance noted in issue.

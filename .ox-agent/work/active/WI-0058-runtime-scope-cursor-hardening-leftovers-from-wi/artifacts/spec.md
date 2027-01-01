---
covers:
  - runtime/rt.c
  - runtime/rt.h
  - bootstrap/codegen/native/susp.oxl
  - extra/gui/mock/mock.oxl
  - docs/semantics/ownership.md
  - tests/**
---

# WI-0058 spec — #416 scope-cursor hardening leftovers

Six non-blocking leftovers from the PR #396/WI-0050 review, shipped
as one bundle per ADR-0041. Each item has independent acceptance
criteria; the WI passes when all six hold and the full suite is
green.

## Item 1 — `rt_scope_finish` pending re-check

`rt_scope_finish` (runtime/rt.c ~1694) currently assumes every caller
paired it with a join. Add an unconditional check inside the
existing `s->mu` critical section: if `s->pending != 0`, emit
`fprintf(stderr, ...)` + `abort()` matching rt.c's fatal-invariant
convention. No debug-only gating — the check is ~free (finish
already holds the lock) and the invariant must hold on all builds.

Audit every `rt_scope_finish` call site and confirm each is
preceded by a join (`join_scope`, `rt_scope_join_wait`/
`join_poll`, `rt_scope_join_named`, return-drain paths) so the
check cannot fire on a legitimate path.

## Item 2 — `alloc_in` arena races

Two defects in `alloc_in` (runtime/rt.c ~131-184), both fixed:

- `s->arena_cap = ARENA_CAP` becomes `__atomic_store_n(&s->arena_cap,
  ARENA_CAP, __ATOMIC_RELEASE)` — readers already use ACQUIRE loads.
- `__sync_fetch_and_add(&s->arena_off, total)` overshoot: after the
  add, if the post-check fails (claim exceeds cap), roll the claim
  back with `__sync_fetch_and_sub(&s->arena_off, total)` before
  falling through to the heap path, so `arena_off` cannot inflate
  permanently.

Invariant after fix: `arena_off <= arena_cap` whenever no heap
fallback is in flight; a scope that hits the cap once can still
arena-allocate later smaller requests correctly.

## Item 3 — drop dead scope-alloc API

Remove `rt_scope_alloc_current()` and `rt_scope_alloc_set()`:
function bodies in runtime/rt.c (~1550-1551), declarations in
runtime/rt.h (~638-639), and the `rt_scope_alloc_set` entry in the
llvm.oxl descriptor table (~996-997). `rt_scope_alloc_redirect` and
`rt_scope_parent` remain — they are the live surface used by
codegen.oxl/llvm.oxl emitters.

## Item 4 — document return-operand ancestor-arena behavior

`docs/semantics/ownership.md` gains a paragraph stating: an explicit
`scope {}` block inside a return operand or defer allocates into the
surviving ancestor's arena (rt_scope_enter_impl skips cursor glue
while `task_alloc_redirected()`); inner-scope reclamation is a
no-op, so the effect is retention only, not a leak.

## Item 5 — susp lane void-operand skip

`lsusp_ret` in bootstrap/codegen/native/susp.oxl (~1144+) must
mirror the plain lane's `k_void` check (lower.oxl:5217-5223): for a
void susp fn, `return side()` evaluates `side()` for effect and
stores nothing to fr+32.

First reproduce: a void susp fn whose return operand is a
side-effecting call, on the native lane. If the probe shows a worse
miscompile than an extra store (per ADR-0041), escalate rather than
paper over. The fix itself is the void check + skipping the operand
store; effect evaluation must still happen.

## Item 6 — `prop_intern` dedup

extra/gui/mock/mock.oxl `prop_intern` (~142-154) must compare string
CONTENT against existing interned entries before own-copying: a
prop set to the same value reuses the interned string (no new MS
node, no new copy). The own-copy itself stays — callers may pass
transient storage. O(n) walk per set is acceptable for a mock.

## Acceptance criteria (verify)

1. `rt_scope_finish` contains an unconditional `pending != 0` →
   fprintf+abort check inside `s->mu`; all call sites audited.
2. `arena_cap` store is `__atomic_store_n` RELEASE; `arena_off`
   overshoot rolls back before heap fallback; `grep` shows no plain
   `arena_cap =` store and no uncompensated `fetch_and_add` path.
3. `rt_scope_alloc_current`/`rt_scope_alloc_set` absent from rt.c,
   rt.h, and llvm.oxl; `rt_scope_alloc_redirect`/`rt_scope_parent`
   still present and referenced by emitters.
4. ownership.md contains the ancestor-arena paragraph.
5. Native-lane void susp fn `return side()` evaluates the operand
   for effect and stores nothing; repro/behavior evidence recorded
   in the work item artifacts.
6. Repeated same-value prop sets do not grow the intern table;
   tests__gui_mock still passes.
7. `scripts/stage0.sh` + `tests/run.sh ./target/oxl` fully green
   (rt.c changes require rebuilding `target/liboxlrt.a` AND
   `target/oxl` before tests run).

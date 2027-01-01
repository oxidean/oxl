# WI-0058 brainstorm — #416 scope-cursor hardening leftovers

## Problem restated

Issue #416 collects six non-blocking review leftovers from PR #396.
The discovery artifact captured only the first two; the issue body
lists all six. They span three subsystems: runtime scope/arena
(rt.c/rt.h), native susp-lane codegen (susp.oxl), gui mock
(extra/gui/mock), plus one doc touch.

## Item inventory (verified against source)

1. **`rt_scope_finish` pending re-check** (rt.c:1694) — assumes join
   ran; never checks `s->pending`. All current callers pair it with
   join_poll/join_wait/join_scope, but a future path attaching a
   child between join and finish silently orphans it. Fix shape:
   debug assert under s->mu, or document the invariant loudly.
   Callers to audit: join_scope (~1624), rt_scope_join_named (~802),
   return-drain paths (rt_scope_join_wait + finish).

2. **`alloc_in` arena races** (rt.c:131-165) — two real defects:
   - `s->arena_cap = ARENA_CAP` (line 152) is a PLAIN store inside
     s->mu while readers at 159/164 use `__atomic_load_n(...,ACQUIRE)`
     — formal data race on weakly-ordered targets (aarch64/ARM).
   - `__sync_fetch_and_add(&s->arena_off, total)` (line 162) claims
     `total` whenever the PRE-CHECK `aoff + total <= acap` held for
     some reader — two racers both pass, the second claim pushes
     `arena_off` past cap; post-check catches it and falls to heap,
     but `arena_off` stays inflated → every subsequent alloc fails
     the cap check → permanent silent heap fallback for that scope.
     Fix shapes: atomic cap store + clamp/compensate the off claim
     (CAS loop or fetch-add-then-subtract on overshoot).

3. **`rt_scope_alloc_current()`/`rt_scope_alloc_set()` dead API**
   (rt.c:1550-1551, rt.h:638-639) — zero callers repo-wide. The
   emitters use `rt_scope_alloc_redirect` + `rt_scope_parent`
   (codegen.oxl:4691/5736, llvm.oxl:1721) which internally manipulate
   `tls_alloc_scope`. llvm.oxl:996-997 declares `alloc_set` in its
   descriptor table — leftover surface, not a live call. Fix shape:
   drop both functions + the rt.h decls + the llvm descriptor entry;
   "wire" has no candidate caller — the redirect path subsumes them.

4. **Explicit `scope {}` in return operand/defer allocates into the
   surviving ancestor arena** — `rt_scope_enter_impl` skips cursor
   glue while `task_alloc_redirected()`; inner-scope allocations
   during a redirected return land in the ancestor's arena.
   Reclamation is a no-op for inner scopes; retention only.
   Doc-only fix: paragraph in docs/semantics/ownership.md.

5. **susp lane `lsusp_ret` void-operand asymmetry** (susp.oxl:1144+)
   — plain lane (lower.oxl:5217-5223) skips void operands
   (`return side()` in a void fn evaluates for effect, stores
   nothing); susp lane stores/copies the operand to fr+32
   unconditionally. Fix: mirror the k_void check in lsusp_ret —
   evaluate for effect, skip the fr+32 store. Needs a native-lane
   susp test with a void susp fn returning a side-effecting call.

6. **`prop_intern` own-heap copy on every set** (mock.oxl:142-154)
   — intern table appends an MS node + own-copies the string on
   EVERY prop set including same-value overwrites; bounded leak in
   mock usage. Fix shape: dedup check — walk g_pstrs comparing
   `l.s == c`? No: the copy is needed because `t` names caller
   storage; dedup must compare CONTENT before copying (str_eq on
   existing entries, reuse the interned string). O(n) per set is
   fine for a mock. tests__gui_mock (sect ~72) is the coverage lane.

## Options

### A — all six in this WI (recommended)

One pipeline cycle clears issue #416 entirely. Items are each
small (assert/doc ~lines, race fix ~20 lines, dead-API drop ~10
lines, susp parity ~15 lines + test, mock dedup ~20 lines) and land
in disjoint files — low merge-collision surface, one review pass.

- Pros: board clears #416 in one ship; the issue IS a leftovers
  grab-bag — splitting it just re-creates the same bag as new issues.
- Cons: review surface spans rt.c/rt.h, susp.oxl, mock.oxl, docs —
  four subsystems in one PR; susp-lane change needs native-lane
  test evidence the rt.c items don't.

### B — split: scope-cursor core (1-4) here, susp+mock (5-6) as follow-ups

Honors the WI title literally ("scope-cursor hardening"); items 5-6
aren't scope-cursor at all. Would file them as new issues/WIs.

- Pros: tighter review scope; each WI maps to one subsystem.
- Cons: two more full pipelines for ~35 lines of total change;
  the issue stays open until both halves ship; pipeline overhead
  dwarfs the code delta.

### C — minimal: races only (2) + assert (1), defer 3-6

- Rejected as primary: leaves 4 of 6 issue items open — doesn't
  clear the board; recorded for disagreement.

## Recommendation

**Option A.** The issue is explicitly a leftovers collection;
each item is independently small and testable; one ship cycle
clears it. Per-item staging inside the plan keeps reviews honest.

## Open questions for specify

- Item 1: assert (debug-only, may be compiled out) vs unconditional
  `pending == 0` check that logs/aborts — pick based on whether
  rt.c has an assert convention (OXL_DEBUG? NDEBUG?).
- Item 2: overshoot fix — CAS loop on (off,total) vs
  fetch-add-then-compensate (`arena_off -= total` when post-check
  fails). CAS is cleaner but changes the hot-path atomic profile;
  compensate is one extra RMW only on the rare overshoot.
- Item 3: confirm llvm.oxl descriptor entry is truly dead (no
  emitter emits a call to rt_scope_alloc_set/rt_scope_alloc_current).
- Item 5: does a void susp fn's `lsusp_ret` even reach the store
  path (fret1 for void = ?), or does it crash/miscompile today —
  repro first.
- Item 6: dedup compares interned string CONTENT (rt_str_eq?) —
  check the str compare helper name in mock.oxl's imports.

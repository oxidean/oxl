# ADR-0041: #416 scope-cursor leftovers — bundle, atomic arena cap, drop dead scope-alloc API

Status: accepted (WI-0058, #416) — 2027-01-02

## Decision

Ship all six non-blocking leftovers from the PR #396 review in one
work item, staged per-item:

1. `rt_scope_finish` gets an unconditional `pending == 0` check
   inside its existing `s->mu` critical section — `fprintf` +
   `abort()` matching rt.c's fatal-invariant convention (the file
   has no assert macro).
2. `alloc_in` arena defects: `arena_cap` becomes an atomic store
   (`__atomic_store_n` RELEASE, matching the ACQUIRE readers);
   `arena_off` overshoot is repaired at claim time — after the
   `__sync_fetch_and_add`, if the post-check fails the claim is
   rolled back (`__sync_fetch_and_sub`) so `arena_off` cannot
   inflate permanently.
3. `rt_scope_alloc_current()`/`rt_scope_alloc_set()` are dropped —
   functions, rt.h declarations, and the llvm.oxl descriptor-table
   entry. `rt_scope_alloc_redirect` is the live surface and
   subsumes both.
4. The return-operand/defer ancestor-arena behavior is documented
   in `docs/semantics/ownership.md` — no code change.
5. `lsusp_ret` mirrors the plain lane's `k_void` operand skip —
   evaluate for effect, no fr+32 store.
6. `prop_intern` dedups on string content before the own-copy —
   same-value overwrites reuse the interned string.

## Supporting bindings

- **Bundle rationale.** #416 is explicitly a leftovers
  collection; each item is small (single-digit to ~30 lines) and
  lands in disjoint files (rt.c/rt.h, susp.oxl, mock.oxl, docs).
  Splitting into per-subsystem WIs would re-create the same
  grab-bag as new issues at ~8x pipeline cost per line changed.
- **Correctness bar for item 2.** The `arena_cap` race is a formal
  C11 data race (weakly-ordered targets can observe the plain
  store late or torn); the `arena_off` overshoot is a liveness
  defect — post-check keeps correctness but permanently degrades
  the scope to tracked-heap allocation. Both must be fixed;
  neither may be deferred.
- **Dead-API removal is safe by construction.** Repo-wide search
  confirms zero callers; `llvm.oxl:996-997` references
  `rt_scope_alloc_set` only inside a descriptor table that no
  emitter populates with a call site. Removal is verified by
  build + full suite.
- **Item 5 is a parity fix, not new semantics.** The plain lane's
  void-operand skip (lower.oxl:5217-5223) is the spec; susp lane
  must match. A repro probe (void susp fn `return side()`) gates
  the fix — if it already miscompiles worse than an extra store,
  escalate rather than paper over.
- **Item 6 keeps mock semantics.** Dedup is by content equality on
  the interned copy; the copy itself stays (callers may pass
  transient storage). O(n) walk per set is acceptable for a mock
  backend.

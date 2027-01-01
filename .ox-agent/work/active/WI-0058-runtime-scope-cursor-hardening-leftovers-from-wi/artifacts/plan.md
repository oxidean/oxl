# WI-0058 plan — #416 scope-cursor leftovers (6 items)

Per ADR-0041 and spec.md. Stages ordered so each lands independently
verifiable; the full-suite gate runs once at the end (rt.c changes
need `scripts/stage0.sh` rebuilding BOTH `target/oxl` and
`target/liboxlrt.a` before `tests/run.sh`).

## Stage 1 — runtime core (items 1, 2, 3)

Files: `runtime/rt.c`, `runtime/rt.h`, `bootstrap/codegen/native/llvm.oxl`.

- 1a. `rt_scope_finish`: inside existing `s->mu` critical section add
  `if (s->pending != 0) { fprintf(stderr, "oxl: rt_scope_finish with pending=%lld\n", ...); abort(); }`.
  Audit all call sites (join_scope ~1624, rt_scope_join_named ~802,
  return-drain paths) — record audit in work item notes.
- 1b. `alloc_in`: `s->arena_cap = ARENA_CAP` →
  `__atomic_store_n(&s->arena_cap, ARENA_CAP, __ATOMIC_RELEASE)`.
  After `__sync_fetch_and_add(&s->arena_off, total)`, when the
  post-check fails add `__sync_fetch_and_sub(&s->arena_off, total)`
  before heap fallback.
- 1c. Delete `rt_scope_alloc_current`/`rt_scope_alloc_set` from rt.c
  and rt.h; remove the `rt_scope_alloc_set` llvm.oxl descriptor
  entry (~996-997). Keep `rt_scope_alloc_redirect`/`rt_scope_parent`.

Gate: `bash scripts/stage0.sh` clean; `grep -n "arena_cap =" runtime/rt.c`
shows only the atomic store; dead symbols absent.

## Stage 2 — susp lane void-operand parity (item 5)

Files: `bootstrap/codegen/native/susp.oxl`, possibly a new test.

- 2a. REPRO FIRST: void susp fn `return side()` on the native lane —
  check whether it already miscompiles (worse than an extra store).
  Per ADR-0041: if worse, STOP and escalate.
- 2b. Mirror lower.oxl:5217-5223's `k_void` check in `lsusp_ret`:
  void susp fn evaluates the operand for effect, skips the fr+32
  store.
- 2c. Test: extend an existing susp/native test or add a focused
  one — void susp fn whose return operand calls a side-effecting
  fn; assert the effect ran exactly once and return is clean.

Gate: repro evidence + test green on native lane.

## Stage 3 — docs + mock (items 4, 6)

Files: `docs/semantics/ownership.md`, `extra/gui/mock/mock.oxl`.

- 3a. ownership.md: paragraph on explicit `scope {}` in return
  operand/defer allocating into surviving ancestor arena
  (task_alloc_redirected skips cursor glue); inner-scope reclaim is
  a no-op → retention only.
- 3b. `prop_intern`: before own-copy, walk `g_pstrs` comparing
  content; on match reuse the interned string, skip new node+copy.
  Confirm the content-compare helper available to mock.oxl (str `==`
  or rt_str_eq equivalent).

Gate: `tests__gui_mock` green; intern table does not grow on
same-value re-set (assert via existing mock test hooks or a small
probe if the table is observable).

## Stage 4 — full verification

- `bash scripts/stage0.sh && tests/run.sh ./target/oxl` — all
  sections green including `g1 gui: mock backend` and every susp/
  lscope section.
- Self-review diff per file; confirm no AI-attribution strings, no
  stray edits outside the six items.

## Risks / assumptions

- susp.oxl is compiled into the stage0 driver — edits there DO
  require `OXL=target/oxl scripts/stage0.sh emit` regen (unlike
  rt.c). Plan accounts: stage-2 rebuild before its test.
- Item 5 repro outcome is the only open behavioral unknown; the
  escalate path is pre-authorized by ADR-0041.
- llvm.oxl descriptor removal assumes the table entry is dead
  metadata, not an emitted call — verified zero callers at
  brainstorm; stage-1 gate re-confirms via build.

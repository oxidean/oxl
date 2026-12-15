# ADR-0032: susp frames land staged (defer → clos → poll machines); resume dispatch lowers to cmp/brc; lane-side frame layout

Status: accepted (WI-0049) — 2026-12-15

## Decision

WI-0049 closes the ADR-0031 fork-6 carve in three staged
deliverables, each gated on its `tests/native_carve.txt` delta:

1. **`k_deferp`/`k_deferr` (plain-fn defers)** — the lane emits
   `rt_defer_mark` at fn entry, `rt_defer_push(thunk, env)` per
   defer plan, and `rt_defer_drain_to(mark)` at exits; each defer
   site generates a thunk LirFn that unpacks the env and calls the
   recorded callee. The runtime owns the defer stack
   (rt.c:698-732, task-scoped, survives suspends) — the lane adds
   no drain semantics of its own.
2. **`k_clos`** — closure env record + callee boxed into the
   callable shape the WI-0045 callv/indirect machinery already
   consumes.
3. **Susp poll machines** — susp fns lower to the C lane's
   `o_frm_*`/`o_poll_*` contract: a per-inst frame struct carrying
   `{cur_scope, state, child, _dmark, result, params, locals}` and
   a poll fn dispatched on `fr->state`, driven unchanged by rt.c's
   executor. No second executor model (WI-0043 spec binding).

Supporting dispositions:

- **Resume dispatch lowers to `cmp`/`brc` chains**, not a jump
  table: `k_swt` stays carved for now (no jump-table reloc class in
  the object writers; resume arity is small). If `k_swt` later
  shows up on merit for plain switch lowering, it lands as a
  lowering expansion or its own encoder case then.
- **Frame layout is a lane-side offset table**, not a synthetic
  CkRes struct: fields addressed by explicit base+offset `k_ld`/
  `k_st`, layouts asserted in tests — the ADR-0013 fork-4 pattern
  (layout from explicit field lists, never assumed).
- **All susp locals live in the frame** (the C-lane model): no
  liveness-across-park analysis in the first landing; regalloc sees
  frame access as ordinary load/store.
- **Park sites emit inline ordinary ops** (frame build, state
  store, child poll call, non-READY early return) — no `k_park`
  op kind.

## Consequences

- The carve list is the acceptance instrument: each stage must
  produce a measurable `native_carve.txt` shrink, and unlisted
  fork-6 diags stay regressions.
- Defer thunks are generated `LirFn`s — they exercise the same
  codegen path as poll fns will, so stage 1 derisks stage 3's
  shape.
- `k_swt` remaining carved is an explicit coverage admission —
  recorded here so a later reader doesn't read it as an oversight.
- Defer of `assert`/non-`rt_` builtins keeps the WI-0045 loud-diag
  disposition.
- Carve ordering puts the simplest runtime-backed piece first and
  the only genuinely new machinery (poll machines) last.

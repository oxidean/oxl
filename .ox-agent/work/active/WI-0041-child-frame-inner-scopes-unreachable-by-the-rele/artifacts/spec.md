---
covers:
  - runtime/rt.c
  - runtime/rt.mjs
  - tests/probes/inner_scope_orphan.c
  - tests/probes/inner_scope_orphan.mjs
  - tests/defer_trap.oxl
---

# WI-0041 spec — child-frame inner scopes unreachable by the release walk (issue #325)

Direction: **ADR-0026** — the ADR-0025 orphan walk runs per frame:
parent `fr->cur_scope` first, then each inline child's `cur_scope`
while the spine stays linked; `task_unref` frees the chain at
`holds == 0` (live orphan scopes are inline fields of child frames —
release-time free was caught in review as a residual UAF).

## 1. Problem

`task_release_frame` frees the inline susp-call child chain
(`fr->child`) unconditionally after the parent-frame cur_scope walk.
Each child frame has its own `cur_scope` pointing at ITS innermost
live scope. Those scopes' parent links top at the callsite scope — a
member of the parent's chain — but the parent's walk never enters the
child's chain. Inner scopes are inline frame fields (`sc_i` emitted
slots), so `free(c)` frees live `RtScope` objects; `scope_cancel_tree`
marked `cancel` but never `orphan`, and a late `scope_done` from a
task spawned inside a child-frame scope writes into freed frame
memory.

## 2. Change surface

| site | change |
|---|---|
| rt.c `task_release_frame` | extract the walk body into a helper (start scope → walk); run on `t->frame->cur_scope` (unchanged), then on each `c->cur_scope` with the spine kept linked; `task_unref` frees the spine at `holds == 0` |
| rt.mjs settle/release | identical: per-child `cur_scope` walk before dropping the child links — descending `c.child ?? c.inner` (js.oxl iface-rewrap wrappers hang the real callee frame on `.inner`) |
| tests/probes/inner_scope_orphan.{c,mjs} | add child-frame variant: susp-call child frame parked in its own inner scope, parent cancelled-after-start — assert the late `scope_done` lands on a marked scope (no UAF, teardown runs) |
| tests/defer_trap.oxl | scenario where the callee's frame holds a live inner scope while the caller unwinds |

## 3. Contract

- Every frame freed by `task_release_frame` gets its `cur_scope`
  orphan-walked first — parent first, then each child in chain order.
- Child walks terminate via the existing `dead || orphan` stop: the
  chain tops at the callsite scope already marked by the parent walk.
- The ADR-0025 lock protocol applies unchanged per chain (link_mu pin,
  `x->mu` recheck, live-orphan temp pending ref → wake → scope_done).
- Emitted code unchanged; rt.c stays layout-agnostic — `cur_scope` is
  the only per-frame entry point.
- rt.mjs semantics identical (no locks; same mark/walk/teardown order).

## 4. Acceptance

- [ ] probes: child-frame orphan scenario reproduces pre-fix UAF path
      and is clean post-fix (both lanes)
- [ ] `tests/defer_trap.oxl` new scenario passes both lanes
- [ ] full `tests/run.sh` green on ubuntu/macos/windows CI
- [ ] no regression in WI-0040's inner_scope_orphan probes

## 5. Out of scope

- Any change to scope creation/`sc_i` emission in codegen
- Child frames freed by emitted code during live suspension (normal
  path — their scopes drain through suspend-resume protocol)

# WI-0041 discovery — child-frame inner scopes vs release walk (#325)

## Code map
- `runtime/rt.c:736` `task_release_frame(t, trapped)` — post-#321: walks
  `fr->cur_scope` → `t->scope` marking orphans (link_mu pin, x->mu recheck,
  live-orphan temp pending ref + scope_cancel_wake + scope_done).
- `runtime/rt.c:779-785` — child-free loop: `for (c = fr->child; c; c = n)
  { n = c->child; free(c); }` runs unconditionally, after the walk.
- `runtime/rt.h:138-147` — `RtFrame{cur_scope, state, child}`; emitted
  scope slots (sc_i) live in the frame body — inline scopes die with the
  frame that owns them.
- `runtime/rt.mjs:685-700` — JS-lane release walk; same child handling.

## Mechanism
Susp-call child frames are inline-owned by the parent (RtSuspDesc make/
poll). Each child has its own `cur_scope` pointing at ITS innermost live
scope; those scopes' `parent` links run up through the callsite scope —
a member of the parent's chain — but the parent's walk never enters the
child's chain. Freeing the child frame frees the scopes inline in it;
tasks spawned inside still hold pending refs, and their late
`scope_done` writes into freed memory.

## Fix shape
For each `c` in `fr->child`: run the same orphan walk starting at
`c->cur_scope` before `free(c)`. Termination is automatic — the child
chain tops at the callsite scope, already dead/orphan-marked by the
parent's walk. Extract the walk body into a helper callable per frame.

## Parity
rt.mjs mirrors: per-child cur_scope walk before dropping the child ref.

## Verification
- Extend tests/probes/inner_scope_orphan.{c,mjs}: susp-call child frame
  parked inside its own inner scope + parent cancelled + drain-trap.
- defer_trap.oxl scenario: susp callee frame holding inner scope while
  caller unwinds.

# ADR-0026 — release walk runs per inline child frame before fr->child free

## Status

Accepted — extends ADR-0025 (release walk on every settle).

## Context

ADR-0025 made `task_release_frame` walk `fr->cur_scope` on every exit,
covering the settling task's own inner scopes. Susp-call child frames
are inline-owned: emitted code links them on `RtFrame.child` during a
live suspension and NULLs the link when it frees one itself; a task
that settles without re-entering the poll (cancel-while-parked, trap,
RT_CANCEL) leaves the chain for `task_release_frame` to free.

Each child frame carries its own `cur_scope` — its innermost live
scope at last suspend. Those scopes' `parent` links top out at the
caller's scope at the callsite, a member of the parent's walk chain,
but the parent's walk never enters the child's chain: the child
frame's inner scopes stay unmarked by `scope_cancel_tree` (cancel,
never orphan). Since inner scopes are inline frame fields, the
unconditional `free(c)` frees live `RtScope` objects; a task spawned
inside a child-frame scope then writes into freed memory in its late
`scope_done`.

## Decision

Run the same orphan walk on **every** frame before it is freed: the
parent frame's `fr->cur_scope` first (unchanged), then each child
`c`'s `cur_scope` ahead of `free(c)`. Extract the walk body into a
helper callable per starting scope.

- Termination is automatic: a child's scope chain tops at the callsite
  scope, already `dead`-or-`orphan` marked by the parent's walk — the
  existing stop condition ends the child walk with no dedup.
- The ADR-0025 protocol applies unchanged per chain: `link_mu` pin,
  `x->mu` recheck, `dead || orphan` stop, live-orphan temp pending
  ref → `scope_cancel_wake` → `scope_done`.
- rt.mjs mirrors: per-child `cur_scope` walk before dropping the child
  link in the settle path.

## Consequences

- rt.c stays layout-agnostic — no `sc_i` offsets or codegen changes;
  the walk reaches child scopes through `cur_scope` alone.
- The spine's lifetime moves with the walk: child frames stay linked
  through `task_release_frame` and are freed by `task_unref` when
  `holds` reaches 0. A live orphan's scope is an inline field of its
  child frame — the ADR-0025 owner hold pins `t`'s block
  (`frame == t + 1`), not the separately-malloc'd spine — so freeing
  at release would free a live scope. The orphan holds keeping `t`
  allocated are exactly what keeps the spine allocated: last dropper
  frees both.
- Child frames freed by emitted code during live suspension are
  unaffected — their scopes drain through the normal suspend-resume
  scope protocol.
- A late `scope_done` from a task spawned inside a child-frame scope
  now lands on a marked (orphaned, drained-or-draining) scope inside
  still-allocated frame memory.

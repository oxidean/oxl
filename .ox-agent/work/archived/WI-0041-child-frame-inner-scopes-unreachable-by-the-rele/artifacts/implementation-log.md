# WI-0041 implementation log — child-frame inner scopes (#325)

## Red (pre-fix)
- C probe cases 9-11: `assert(cinner.orphan == 1)` aborts — child
  frame's scope chain never walked before free(c).
- JS probe child-frame checks: `FAIL child-frame inner orphan-marked`
  / `FAIL child-frame inner torn down` on unpatched rt.mjs.

## Change
- rt.c: extracted the ADR-0025 walk into `release_scope_walk(t, x)`;
  `task_release_frame` runs it on `fr->cur_scope`, then per linked
  child `c` on `c->cur_scope`; the spine stays linked and
  `task_unref` frees the chain at `holds == 0`. (Rework after
  code-review: release-time `free(c)` freed live orphan scopes — an
  orphan's `task_ref` hold pins the task block, not the child frame.)
- rt.mjs: `release_scope_walk` helper; per-child walk descending
  `c.child ?? c.inner` (js.oxl iface-rewrap wrappers hang the real
  callee frame on `.inner`) before `t.frame.child = null` drops the
  links — GC covers frame lifetime.
- No codegen/emitted-layout changes — `cur_scope` is the only entry
  point per frame.

## Green (post-fix)
- C probe: 11/11 cases pass.
- JS probe: 10/10 checks pass (child-frame checks flip FAIL→ok).
- defer_trap.oxl native (worktree toolchain, patched rt.c): all
  markers incl. 'post-cancel caller defer ran' +
  'callee-scope task drained' + 'child-frame scope joined';
  'trap 3 escaped top scope' exit as expected.
- defer_trap.oxl JS (worktree rt.mjs): same markers, trap exit rc=1.

## Test additions
- tests/probes/inner_scope_orphan.c: cases 9 (child orphan+dead),
  10 (grandchild spine), 11 (child live-orphan drain).
- tests/probes/inner_scope_orphan.mjs: child-frame inner checks.
- tests/defer_trap.oxl: midcaller→callee_parked→ctask scenario under
  cancel; run.sh marker assertions on all lanes (cgen, l3, js).

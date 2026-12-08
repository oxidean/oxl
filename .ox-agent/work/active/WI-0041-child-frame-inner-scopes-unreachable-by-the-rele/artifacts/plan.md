# WI-0041 plan

1. `runtime/rt.c task_release_frame`: extract the cur_scope walk body
   (lines ~741-773) into a helper taking (t, start scope); call it on
   `t->frame->cur_scope`, then inside the child-free loop on
   `c->cur_scope` before `free(c)`.
2. `runtime/rt.mjs`: same shape — extract the walk in the settle
   release; run per child frame before the child link drops.
3. `tests/probes/inner_scope_orphan.{c,mjs}`: add a child-frame case —
   susp-call child parked inside its own inner scope, parent cancelled
   mid-suspension; assert child scopes get orphan-marked/drained
   before free (patched vs unpatched run).
4. `tests/defer_trap.oxl`: scenario with a susp callee holding an inner
   scope while the caller unwinds — both lanes.
5. Verify: full `tests/run.sh` locally + CI; WI-0040 probe cases still
   green.
6. Artifacts: implementation-log + shipping; stages advance per
   pipeline.

# WI-0040 plan

1. `runtime/rt.c task_release_frame`: `!trapped` gate → unconditional
   walk, `x->dead` early break (never lock a torn-down scope's
   destroyed mutex).
2. `runtime/rt.mjs task_release_frame`: same shape — `t.is_frame` gate
   + `x.dead` break.
3. `tests/defer_trap.oxl`: third scope — root task parked inside an
   inner scope, cancelled-after-start, boom() trap in the settle
   drain; `main drained` marker proves drain continuation.
4. Verify: C probe on rt.c internals (5 cases) + node probe driving
   drain()/settle_skipped (4 checks), each run patched vs unpatched;
   defer_trap on llvm + js lanes.
5. Artifacts: ADR-0025 + spec/plan/log/shipping; intake → shipping.

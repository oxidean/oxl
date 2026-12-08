# WI-0039 plan

1. Wait for #310 merge (edits the same settle/drain region — stacked
   work would collide); merge main into the worktree.
2. `rt_defer_drain_to`: live-slot incremental pop.
3. `settle_skipped`: capture guard return; `task_release_frame(t,
   t.external ? drained : 0)`.
4. Verify: `oxl test` on the js lane for defer corpus + defer_trap;
   probe the nested-run_root cancel+trap exit code.
5. Artifacts: ADR-0024 + spec/plan/log/shipping; intake → shipping.

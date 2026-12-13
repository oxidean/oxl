# WI-0041 shipping — child-frame inner scopes vs release walk (#325)

## Change
- `runtime/rt.c`: `release_scope_walk` (extracted ADR-0025 walk) runs
  on `fr->cur_scope` then per linked susp-call child frame's
  `cur_scope`; the spine stays linked until `task_unref` frees it at
  `holds == 0` — live orphan scopes inline in child frames keep their
  memory until their pending children drain.
- `runtime/rt.mjs`: identical marking pass before the child links drop
  (GC covers frame lifetime — only the marks mattered).
- `tests/probes/inner_scope_orphan.{c,mjs}`: child/grandchild/live-
  orphan cases; C probe is layout-faithful (scope inline in the frame
  block) and ASan-clean.
- `tests/defer_trap.oxl` + `run.sh`: cancel-mid-susp-call scenario,
  markers asserted on every lane.

## Release notes
Fixed a use-after-free in the runtime scheduler: tasks cancelled (or
trapped) while suspended inside a susp call whose callee frame held a
live inner scope could free that scope under its pending children.
Both lanes now orphan-mark child-frame scope chains before the spine
is freed — and the spine lives until the last orphan drains.

## Evidence
- C probe: 11/11 cases; ASan clean (pre-rework build produced a real
  heap-use-after-free — the rework is verified, not assumed).
- JS probe: 6/6 checks, red→green verified.
- defer_trap: all lane markers + expected trap exit, native + JS.

## Rollback
Revert `936e17a` + `ed8e4b7` (+ `9cfc4ce` docs) — restores prior
behavior; no persisted state.

## Risks / notes
- Probes aren't wired into run.sh (consistent with WI-0040's choice —
  flagged by reviewers; candidate follow-up).
- Stacked on wi0040 head b47e7a4 — PR waits for #324 to merge, then
  retargets clean onto main.

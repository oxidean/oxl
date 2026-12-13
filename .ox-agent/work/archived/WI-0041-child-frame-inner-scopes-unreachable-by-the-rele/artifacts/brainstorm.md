# WI-0041 brainstorm — child-frame inner scopes (#325)

## Options (from the issue)
- **A. Per-child walk before free** — extract the release walk; run it on
  `c->cur_scope` for each child `c`, then `free(c)`. Both lanes.
- **B. Register child scope slots on the release chain** — runtime would
  need emitted `sc_i` slot offsets (codegen-private) or a per-frame link
  field; heavier, layout-coupled.

## Decision: A
- Child scope chains top at the callsite scope — already marked by the
  parent's walk, so per-child walks self-terminate. No dedup needed.
- Reuses the ADR-0025 protocol verbatim: link_mu pin → x->mu recheck →
  dead||orphan stop → live-orphan temp pending ref → wake → scope_done.
- Keeps rt.c layout-agnostic; zero codegen changes.

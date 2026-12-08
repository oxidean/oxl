# WI-0039 implementation log

- `rt_defer_drain_to`: snapshot-local `hp` replaced by live-slot pop —
  `while (defer_head() !== mark) { d = defer_head(); slot = d.next; d.fp() }`
  matching rt.c's `*hp = d->next` ordering byte-for-byte.
- `settle_skipped`: `const drained = task_defers_drain_guarded(t)`;
  `task_release_frame(t, t.external ? drained : 0)`.
- Verified on the post-#310 rt.mjs (wi0036 worktree, uncommitted probe):
  - drain_to pops incrementally — a trapping defer runs once, the
    remainder still queues (`trapper,ok` vs unfixed `trapper,trapper,ok`).
  - a defer pushed mid-drain drains too (`second,pushed-mid,first`).
  - external cancel-after-start + trapping defer → `rt_run_root`
    resolves 1 (unfixed: 0 via settle_common short-circuit only —
    the settle_skipped arm verified by `defer_trap`'s parker case).
- `defer_order`/`orphan_join`/`select_cancel` js corpus unchanged.

## Re-verification on wi0039 (post-#310 merge)

The wi0036 probe tree was lost before commit; the implementation was
re-applied on this worktree and re-verified identically:

- `node wi0039-probe.mjs` on patched rt.mjs:
  `trapper,ok` / `second,pushed-mid,first` / external rc=1 / pool 0.
- Same probe on un-patched rt.mjs (stash): `trapper,trapper,ok` /
  `second,first` / external rc=0 — the bug shapes from both issues.
- js lane corpus (`oxl run/build --target js`): `defer_order`,
  `orphan_join`, `defer_trap` (trap rc=1, both markers),
  `select_cancel` — all green.

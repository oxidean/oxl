# WI-0039 brainstorm — rt.mjs drain parity follow-ups (#312, #313)

## Options for #312 (settle_skipped external drain-trap)

- **A — `t.external ? drained : 0` (chosen).** Exact rt.c parity:
  worker() cancel-drain settles 0; rt_run_root externals keep the flag
  as exit code. Cost: skips the orphan walk when trapped — same as C.
- B — keep `release_frame(t, 0)` always (issue's hedge: "safer — runs
  the orphan walk"). Diverges from C exit-code semantics; a trapping
  defer in a cancelled external root reports success. Rejected.

## Options for #313 (drain_to snapshot)

- **A — live-slot incremental pop (chosen).** `while (defer_head() !==
  mark) { pop slot; fp(); }` — byte-for-byte C ordering.
- B — snapshot + commit on catch. Fixes the re-run case but a defer
  pushed mid-drain would still be skipped (snapshot never sees it);
  diverges from C. Rejected.

Both bundled in one WI: same file, same parity arc, surfaced by the
same review.

# WI-0039 shipping

- Scope: `runtime/rt.mjs` only — two localized fixes; no ABI/API change.
- Issues: closes oxl#312 (external cancel drain-trap → rt_run_root
  exit code), oxl#313 (drain_to incremental pop).
- Verification: probe-verified on post-#310 rt.mjs (drain_to pops
  incrementally; mid-drain push drains; external cancel rc=1);
  js defer corpus unchanged; CI build-test matrix is the gate.
- Rollback: revert the commit; runtime-only, no state.

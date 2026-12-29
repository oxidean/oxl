# ADR-0039: loop-effect call coverage — repair the record side, classify exemptions at the query point

Status: accepted (WI-0056, #413) — 2026-12-29

## Decision

Close the `lscope_ceff_bad` fail-open hole by restoring the
record-side invariant rather than widening read-side exemptions:

- `ceff_add`'s early-returns (`len(cur_fn)==0`, `nlo(f)<0`) must not
  let a resolved user callee go unrecorded. Position-less callees
  get synthetic per-Ck ordinal keys so `caller|file|lo` stays
  unique; the `cur_fn==0` case is proven unreachable from
  fn-scoped sweeps or recorded under an explicit global caller.
- A call-site audit enumerates every `call()` dispatch branch that
  completes without `ceff_add`; branches that can carry a resolved
  user callee get recording added.
- `lscope_ceff_bad` then treats a `ceffm` miss as fail-closed
  (`lswhy=4`) except for provably-benign callee shapes: `is_builtin`
  names, enum constructors (`E.V` resolving through `ck.enums`),
  and the `.kind()` accessor spelling.

Fallback: if the audit cannot bound the set of non-recording
dispatch branches, escalate to the placeholder-invariant design —
record every dispatched call at `call()` entry (kind=9
"unclassified") and let real dispatch upgrade it, so a missing key
is unconditionally fail-closed.

## Supporting bindings

- **Fix the mechanism, not the symptom.** The hole exists because
  entries were never written; query-side classification alone
  (resolve-on-miss) duplicates resolution logic in the sweep and
  cannot resolve Field callees' receiver types post-check.
- **Exemptions must be provable, not shape-guessed.** Builtins are
  a fixed name list (`is_builtin`); enum ctors resolve through
  `ck.enums`; `.kind` is the one builtin-ish method spelling. Anything
  else missing an entry is treated as an unrecorded user callee.
- **Audit before surgery.** The `call()` funnel (check.oxl:6429,
  sole caller `expr()`'s Call arm) bounds the search space, but the
  audit is the gate that decides D vs the placeholder fallback.
- **No hot-path regression.** The record-side repairs add at most a
  counter increment and rare map inserts; the sweep-side check adds
  name-list lookups only on the miss path. This must not re-spend
  the WI-0055 compile-time wins.

## Consequences

- Loop bodies containing unrecorded-but-real calls now bail
  (`lswhy=4`) instead of silently passing — strictly more
  conservative, matching ADR-0035's fail-closed posture.
- `ceffv`/`ceffm` grow slightly (synthetic keys, any newly recorded
  branches); `ceffxm` postpass scanning must tolerate them.
- If a future dispatch branch forgets `ceff_add`, the audit's
  coverage argument is what stands between it and a silent hole —
  the placeholder fallback remains the documented escalation.
- Specs of record: none amended — this tightens an internal
  analysis invariant; ADR-0035's fail-closed semantics are
  preserved, not contradicted.

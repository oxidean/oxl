# WI-0056 brainstorm — #413 ceff fail-closed

## Problem restated

`lscope_ceff_bad` (check.oxl:9584) returns benign (0) when the
`ceffm[caller|file|lo]` lookup misses. `ceff_add` (11017) legitimately
skips recording for builtins/enum-ctors, but also early-returns for
`len(cur_fn)==0` and `nlo(f)<0`, and some dispatch branches may never
call it. Any user callee falling into those gaps is treated as
effect-free — fail-open inside a safety analysis (ADR-0035).

Verified mechanics (post-WI-0055 tree):

- `call()` (6429) is the SINGLE funnel for every `parser.Node.Call`
  — reached only from `expr()`'s Call arm (5481). No Call node can
  bypass it; the question is only which dispatch branches record.
- `CEff.kind`: 0 non-user/builtin, 1 opaque, 2 static user fn, 3
  (fail-closed class). Builtin names are a fixed list —
  `is_builtin(n)` at 5455 — callable at sweep time.
- `ck.fns` maps qualified user-fn names; `resolve_named` (4671)
  qualifies a spelling; `ck.enums` + variant lists support enum-ctor
  recognition. All still populated during post-fixpoint sweeps.
- The sweep's `named` gate already fails closed on non-Name/Field
  callees; the hole is exactly Name/Field + missing key.
- Enum ctors `E.V(...)` arrive as Field callees; `.kind()` accessor
  is a Field callee that returns early (call_kind path) without a
  ceff entry — a legitimate exemption that name-shape alone can't
  distinguish from an unrecorded method call.

## Options

### A — classify at sweep time (resolve-on-miss)

On `ceffm` miss in `lscope_ceff_bad`, classify `f` before returning:

- `Name`: `is_builtin(name)` → exempt; else
  `resolve_named`+`ck.fns` hit → user fn → `lswhy=4` bail; neither →
  bail (unresolvable = fail closed).
- `Field`: obj resolves to `ck.enums` member + variant exists → ctor
  exempt; method-name ends `.kind` → exempt (accessor); else → bail.

Pros: zero record-side churn; classification lives at the single
query point; uses existing `is_builtin`/`resolve_named`/`ck.fns`/
`ck.enums` tables. Cons: duplicates resolution logic in the sweep;
Field method calls can't resolve receiver type post-check, so any
legit non-recording method shape becomes a false bail (test suite
would surface these); `.kind` exemption is spelling-based, not
receiver-verified.

### B — record-side invariant (every dispatched call gets an entry)

Insert a placeholder record at the top of `call()` (kind=9 "seen,
unclassified"); teach `ceff_add` to upgrade a placeholder with real
qn/kind/args; add explicit kind=0 records at builtin/enum-ctor
dispatch exits; give position-less callees synthetic unique keys
(per-Ck counter, e.g. `caller|file|lo_neg_N`). Then
`lscope_ceff_bad` treats ANY miss as fail-closed — the exemption set
moves from "missing key" to "explicit kind=0".

Pros: airtight — the invariant "checked call ⇒ entry exists" is
structural, immune to future dispatch-branch omissions; sweep
simplifies to pure table lookup. Cons: most invasive — touches the
hot call path (placeholder alloc per call site; though one map
probe+rare insert, it partially re-spends what WI-0055 just saved);
position-less key synthesis must stay collision-free across the
whole file; placeholder-upgrade semantics in `ceff_add` need care
(existing-key path currently only ORs args).

### C — audit-first surgical fix (keep miss=benign)

Enumerate every `call()` dispatch branch that can complete without
`ceff_add` (the ~6346–7314 call-site list is the recorded set;
builtins/ctors/`.kind`/fnvalue/vtable/iface paths each need
classification). Fix only the branches that can carry user-callee
effects: add `ceff_add` where a resolved user fn slips through, or
narrow exemptions by name. `lscope_ceff_bad` keeps returning 0 on
miss.

Pros: smallest diff; no sweep changes; no hot-path cost. Cons:
correctness rests on audit exhaustiveness — any missed branch is a
silent residual hole; "which branches record" is exactly the kind of
knowledge that decays as dispatch evolves. Works against the
fail-closed direction ADR-0035 pushed.

### D — hybrid: fix early-returns + minimal sweep check

Fix `ceff_add`'s two early-returns so they can't hide user callees:
`nlo(f)<0` gets a synthetic ordinal key; `cur_fn==0` is proven
unreachable from fn-scoped sweeps (or recorded under a global
caller). Then in `lscope_ceff_bad`, on miss apply ONLY the
name-shape exemptions that are provably builtin (`is_builtin` for
Name; enum-ctor + `.kind` for Field) and bail otherwise.

Pros: repairs the mechanism (unrecorded entries) rather than
classifying around it; sweep check stays cheap (name lists + map
hits, no type reconstruction). Cons: still depends on the
call-site audit to prove no other dispatch branch skips recording;
synthetic keys add a small ceffv growth.

## Recommendation

**D**, with C's audit as its first step. Rationale: the hole is
caused by entries that were never recorded, so fixing the record
side (D's early-return repairs + audit-verified coverage) restores
the invariant cheaply; the sweep-side check then only needs to
exempt the provably-benign shapes. B is the "correct" end-state if
the audit reveals dispatch coverage is too fragmented to reason
about — escalate to B if C's audit can't bound the non-recording
set. A is the fallback if record-side surgery proves riskier than
query-side classification.

## Open questions for specify

1. Can `cur_fn==0` recordings ever be observed by a sweep? (Sweeps
   appear fn-scoped — confirm `for_scope_verdict`/postpass only
   walks fn items.)
2. Which `call()` branches complete without `ceff_add`, and which of
   those can carry a resolved user callee? (The audit.)
3. Do position-less callee exprs (`nlo<0`) occur in practice —
   desugared calls, generated nodes — and can two share one fn+file?
4. `.kind()` on a non-enum receiver falls through to method
   dispatch — does that path record? (Determines whether the
   `.kind` sweep exemption can stay spelling-based.)
5. Does `ceffv` order/`ceffxm` postpass scanning assume contiguous
   per-caller keys? (Synthetic keys must not break `ceffxm`.)

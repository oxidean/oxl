# WI-0056 plan — ceff fail-closed for unrecorded loop-effect callees

Spec: `artifacts/spec.md`. Direction: ADR-0039 option D (audit
resolved — placeholder fallback not needed). Governed by ADR-0035
(fail-closed; verdict semantics for recorded calls frozen).

Approach: **record-side repair first, then query-side
classification, parity-gated throughout.** Every stage keeps
`OXL_LOOP_SCOPES=1` verdicts identical on the existing corpus
except where the hole itself applied; new bail cases get explicit
test coverage.

## Stages

- **S1 — ceff_add record-side repairs**
  - Position-less callees: add a per-Ck monotonic counter; when
    `parser.nlo(f) < 0`, key as `caller|file|neg<N>` instead of
    early-returning. Verify `ceffxm` (`file|lo` postpass map)
    consumers tolerate a non-`nlo` key — audit `ceffxm` reads
    before choosing the key shape; if `ceffxm` requires real los,
    store synthetic entries in `ceffm`/`ceffv` only and skip
    `ceffxm` for them.
  - `cur_fn==0`: confirm sweeps only walk fn items (they do —
    verdicts are per-It); leave the early-return but add a comment
    pinning the invariant, or record under caller `""` if any
    global-scope sweep path exists.
  - Gate: self-check compiles; no verdict drift on corpora.

- **S2 — lscope_ceff_bad miss classification**
  On `ceffm` miss, classify `f` before returning benign:
  - `callee_name(f)` non-empty and `is_builtin(name)` → return 0.
  - Field callee: `.kind` suffix → return 0; else resolve obj path
    via `resolve_named`+`ck.enums`+variant check → enum ctor →
    return 0; else `lswhy=4`, return 1.
  - Name callee resolving to `ck.fns` (via `resolve_named`) →
    `lswhy=4`, return 1 (the hole itself).
  - Anything else unclassifiable → `lswhy=4`, return 1
    (fail closed).
  Order matters: builtin check first (cheap string compare), then
  enum/kind exemptions, then user-fn bail, then default bail.
  Gate: existing corpus verdicts unchanged; new hole cases bail.

- **S3 — regression tests**
  Add to `tests/check_lscope_test.oxl` + `tests/testdata/lscope/`:
  - builtin call inside a provably-safe loop → still passes
    (no false bail).
  - enum ctor + `.kind()` in loop → still pass.
  - a case exercising the miss path: hard to construct honestly
    (requires an unrecorded user callee — position-less or a
    dispatch gap); if unreachable from surface syntax, cover via
    the classification unit path and document. At minimum assert
    the exemption paths don't bail.
  Gate: `tests__check_lscope_test` green.

- **S4 — parity + perf + full suite**
  `OXL_LOOP_SCOPES=1` dumps on check.oxl / regexp / lscope
  testdata vs pre-change captures; verdict diffs only where the
  hole applied (expected: none on current corpus — the hole needs
  an unrecorded user callee which current tests may not contain).
  Self-check median-of-9 ≤ ~315ms. `tests/run.sh` ALL TESTS
  PASSED. Regenerate `bootstrap/stage0/oxl.c` (check.oxl is a
  driver source).

## Risks / assumptions

- **Assumption:** no surface-syntax program produces a user callee
  with `nlo<0` or `cur_fn==0` inside a swept loop — S1 makes the
  former safe anyway; the latter is argued unreachable.
- **Risk:** a legit non-builtin Field call shape that never
  records (none found in audit — `.kind`/ctor covered) would newly
  bail. Mitigation: corpus parity in S4 catches it; fallback is
  ADR-0039's placeholder design.
- **Risk:** `ceffxm` consumers assume `lo`-parseable keys — S1
  audits before choosing key shape.

---
covers:
  - bootstrap/check/check.oxl
  - tests/check_lscope_test.oxl
  - tests/testdata/lscope/**
---
# Spec — ceff fail-closed for unrecorded loop-effect callees (WI-0056, #413)

Status: draft
Upstream: issue #413; discovery at
`work/active/WI-0056-*/artifacts/discovery.md`; direction per
ADR-0039 (record-side repair + query-side exemption
classification); governed by ADR-0035 (fail-closed escape
analysis).

## Problem

`lscope_ceff_bad` (check.oxl:9584) returns benign when the
`ceffm[caller|file|lo]` lookup misses. `ceff_add` (11017) skips
recording for builtins/enum-ctors (legitimate) but also for
`len(cur_fn)==0` and `nlo(f)<0`, and the audit below shows dispatch
branches that complete without recording. A statically resolved
user callee in any of those gaps is treated as effect-free inside
the loop-escape analysis — fail-open.

## Audit result (fixes the ADR-0039 gate)

`call()` (6429–7474) is the sole funnel for `parser.Node.Call`
(sole caller: `expr()`'s Call arm, 5481). Branch census:

- 6429–6590: enum-ctor early return, `.kind()` accessor
  (`call_kind`), local fn-value shadow (records kind=1 at 6496),
  Field fn-value (6519), iface/vtable dispatch (6544, kind=1),
  method-sugar receiver probe.
- ~6590–7210: builtin table — every return is an `is_builtin`
  intrinsic; none invokes user code. Legitimate exemptions.
- 7213–7216: unresolved qn → `ceff_add` kind=1 opaque + `t_unk`.
- 7220–7431: sig resolution/arg binding for resolved user fns —
  **no returns**; every resolved user callee reaches 7432.
- 7432: `ceff_add(ck, f, qn, cek, aw)` — kind 2 static user fn,
  kind 1 extern.
- 7464: non-name callee tail — kind=1 opaque.

Conclusion: the only successful non-recording paths are builtins,
enum ctors, `.kind()`, and error (`t_unk`) paths. Option D is
viable; the placeholder fallback (ADR-0039) is not needed.

## Scope

### In

- `ceff_add`: leave early-returns unchanged — position-less
  (`nlo<0`) and global (`cur_fn==0`) calls simply never record;
  sweeps are fn-item-scoped so global calls are unreachable, and
  position-less non-exempt callees fail closed via the miss
  classification below (synthetic keys would be unqueryable — the
  sweep keys on `nlo`).
- `lscope_ceff_bad`: on `ceffm` miss, exempt only provably-benign
  shapes — `is_builtin(callee_name)` for Name callees; enum-ctor
  (`E.V` resolving via `ck.enums`) and `.kind()` suffix for Field
  callees; everything else → `lswhy=4` fail closed.
- Regression tests in `tests/check_lscope_test.oxl` /
  `tests/testdata/lscope/` covering: builtin call in loop (still
  passes), user call in loop (verdict unchanged where recorded),
  and the fail-closed case.

### Out

- The placeholder-invariant redesign (ADR-0039 fallback) — only if
  implementation reveals a non-recording user-callee path the
  audit missed.
- Changing recorded-call semantics (`ceffv`/`ceffm`/`ceffxm`
  contents for normal calls, `geff` lattice, verdict codes).
- WI-0055's compile-time work — this change must not regress the
  ~272ms self-check meaningfully (miss-path classification only).

## Acceptance criteria

1. A loop body containing a call whose callee resolves to a user fn
   but has no `ceffm` entry produces a fail-closed verdict
   (`lswhy=4` / bail), not a pass.
2. Builtin calls (`println`, `len`, …), enum ctors (`E.V(...)`),
   and `.kind()` accessors inside loop bodies keep their current
   verdicts — no new false bails on the existing corpus.
3. `tests/run.sh` green; `check_lscope_test` verdict assertions
   pass; `OXL_LOOP_SCOPES=1` parity holds on check.oxl/regexp
   corpora (verdicts may only change where the hole applied).
4. Checker self-compile stays within ~15% of the post-WI-0055
   ~272ms median (i.e. ≤ ~315ms) — miss-path work is cold.
5. Position-less callee exprs cannot alias each other's ceff
   entries — satisfied by never recording them (no entries, no
   aliasing); the sweep fails them closed via classification.

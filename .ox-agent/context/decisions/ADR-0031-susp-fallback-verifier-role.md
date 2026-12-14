# ADR-0031: susp-fallback mechanism is an explicit carve + spec amendment; `verify_lir` becomes the ABI-contract checker

Status: accepted (WI-0045) — 2026-12-11

## Decision

Two spec-level bindings for phase 2:

**Susp fallback is a carve, not a skip.** If the susp ops
(k_deferp/k_deferr/k_frame/k_clos) can't verify inside WI-0045,
the native lane answers susp-using programs with a
"susp not yet supported by --target native" diagnostic — never
wrong code, never silent C-lane substitution. Corpus entries
requiring susp are explicitly tagged in the lane gate's list so
the coverage hole is enumerable, and the phase-2 acceptance text
is amended in the same change. The deferred susp work re-files
as its own WI; it does not ride phase 3.

**`verify_lir` enforces the ABI contract.** The phase-1 oracle
gains the clobber assertion: no live interval bound to a
caller-saved pN may span a call op. This moves the SysV split
from "encoder convention" to "checked invariant" — a violation
is a diagnostic at LIR level, not a codegen-time mystery. The
same hook is where AArch64 (WI-0046) and Win64 (WI-0047) assert
their clobber sets, so the check is parameterized on the
RegFile's caller-saved prefix rather than hardcoding SysV names.

## Consequences

- A susp carve visibly weakens "full corpus green" — the spec
  amendment is the honest record that acceptance shifted, and
  the tag list is the diff between "green" and "everything".
- Encoder developers get an early, local failure for the highest
  -density bug class (clobbered registers) instead of a wrong
  binary found by the differential oracle.
- Parameterizing the check on RegFile keeps one verifier across
  three ABIs — no per-ISA verifier forks.

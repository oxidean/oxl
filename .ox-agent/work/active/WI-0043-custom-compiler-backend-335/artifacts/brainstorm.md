# WI-0043 brainstorm — custom compiler backend (#335)

## Problem framing

Replace `emit C -> cc -> link` with `emit .o -> link` for 2 ISAs × 3
OSes, keeping the C lane as fallback/reference, plus a 6-target
release matrix. Issue phases 1–5; four open questions filed by the
reporter for reply on the issue.

## Option A — LIR + linear-scan + direct object emit (the issue's design)

`CkRes -> LIR (3-address, vregs, bbs) -> linear-scan regalloc ->
ISA encoder -> object writer (ELF/Mach-O/COFF) -> ld/link.exe`

- Pro: zero compiler dependency at user install time; fastest
  compile path (no text round-trip, no cc frontend); fully
  self-hosted (in-oxl emitters satisfy interfaces.md's
  standalone-toolchain principle); archives become self-contained.
- Con: largest surface — LIR design, regalloc correctness, two
  encoder families (x86_64 variable-length w/ REX+ModRM+SIB is
  substantially harder than fixed-width AArch64), three object
  formats, three C ABIs (SysV AMD64, AAPCS64/Apple-ARM64, Win64
  shadow space + ARM64EC edges).
- Con: the susp/executor contract (ADR-0013 fork #2) must be
  reimplemented at machine level — frame+poll lowering is the
  subtlest part of the existing lanes.
- Spec note: conforms to ADR-0013 (no link-time deps), ADR-0005
  (folds into driver), ADR-0006 (needs deterministic emit for
  fixpoint).

## Option B — emit assembly text + system assembler

`CkRes -> .s -> as/clang-as -> .o -> ld`

- Pro: skips the two hardest pieces (encoder + object writer) —
  `as` handles both; still removes the C frontend dependency;
  textual output preserves the existing `emit_* -> str` seam and
  text-diff debugging.
- Con: still an external tool gate (as/lld ships with binutils or
  Xcode CLT — nearly always present where ld is); slower than A;
  doesn't deliver the issue's "self-hosted control" goal fully —
  and on Windows there is no ubiquitous `as`.
- Verdict: rejected — the marginal win over the C lane is small
  and it abandons the issue's core motivation.

## Option C — invest in the LLVM lane instead (do not build native)

`CkRes -> .ll -> clang -> .o`; ship clang-built binaries.

- Pro: already built (7936-line emitter); clang optimizes;
  `--triple` cross-compile already designed (L3).
- Con: clang ≥15 becomes a hard user dependency — the exact
  external gate the issue wants gone; compile speed bounded by
  clang+LLVM; violates self-hosted motivation. Recorded to preserve
  disagreement: if the native lane stalls, LLVM lane + bundled
  binary releases is the fallback that still kills the *end-user*
  cc requirement (we compile, users download binaries).
- Verdict: rejected as the plan of record; kept as fallback.

## Convergent recommendation: Option A, decomposed

Phase mapping (issue's 5 phases) — recommend milestone
decomposition into per-phase WIs rather than one mega-WI riding
the whole pipeline; org precedent is ADR-0004 milestone scoping.

## Issue open questions — DECIDED (IN-0020, option D adjusted
for build/dev/runtime performance across all platforms)

1. **Primary dev target**: x86_64 + ELF on Linux. CI runners and
   dev machines are linux-x64; SysV is the best-documented ABI;
   ELF is the simplest of the three object formats; `as`/`ld`
   always present. ARM64+Mach-O becomes Phase 3/4 proof rather
   than the reference.
2. **Debug info**: defer DWARF/CodeView until all 6 targets pass
   — correctness gate first; zero emit cost by default, then a
   dedicated debug-info phase.
3. **Linker**: host linker for the ELF/Mach-O phases (`ld`/`ld64`
   always present there), but bundled `lld` is REQUIRED in the
   Windows phase — no ubiquitous Windows system linker exists,
   and windows-arm64 has no hosted runner so it needs
   cross-linking regardless. Not deferred to a follow-up.
4. **Package managers**: Phase 5 covers PKGBUILD + Homebrew +
   WinGet manifests (all platforms); deb/rpm deferred to a
   follow-up issue.
5. **Opt-tier seam (added)**: pipeline default is LIR +
   linear-scan regalloc + peephole — the fastest emit path for
   build and dev-loop performance. The emit pipeline reserves a
   seam for a future higher-optimization release mode (better
   allocation / instruction selection) so runtime perf headroom
   is not designed out.

## Risks preserved for specify/plan

- x86_64 encoder complexity (REX/ModRM/SIB, variable length) vs
  fixed-width AArch64 — argue for AArch64 encoder first *despite*
  ELF/Linux being the primary object target: encoder difficulty
  argues ARM64-first, platform coverage argues x64-first. Fork:
  recommend x86_64 encoder first anyway (primary target gating —
  a working lane on the primary dev platform beats an easier
  encoder on a secondary one).
- Regalloc correctness is the highest-bug-density component —
  differential testing against the C lane (`--emit c` oracle) is
  the strongest available checker.
- Susp fns: if frame+poll proves too deep for Phase 2, phase-gate
  susp support behind a C-lane fallback diag until Phase 4.
- Release matrix: windows-arm64 has no GitHub-hosted runner —
  cross-emission + cross-link required (lld bundling may move from
  "follow-up" to required for that target specifically).

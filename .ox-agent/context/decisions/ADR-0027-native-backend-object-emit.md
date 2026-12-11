# ADR-0027: Native backend — LIR + linear-scan regalloc + direct object emit (ELF/Mach-O/COFF), per-phase milestone, lld on Windows

Status: accepted (WI-0043, IN-0020) — 2026-12-11

## Decision

Issue #335 lands a fourth emit lane: native object emission that
replaces `CkRes -> C text -> cc -> link` with `CkRes -> LIR ->
machine code -> object file -> link` for 2 ISAs (x86_64,
aarch64) × 3 OSes (Linux, macOS, Windows), keeping the C lane as
fallback and correctness oracle. The work decomposes into
per-phase work items per the ADR-0004 milestone precedent rather
than one mega-WI.

Forks resolved:

1. **Direct object emit, not assembly text, not LLVM** — `emit
   .o -> link` is the only option that removes the external
   compiler gate entirely (the issue's motivation), is the
   fastest conceivable compile path (no text round-trip, no
   frontend process), and keeps the toolchain fully self-hosted
   per `interfaces.md`'s standalone principle. Emitting `.s` +
   system `as` was rejected (weak win, still a tool gate, no
   ubiquitous `as` on Windows); investing in the LLVM lane was
   rejected as plan of record because `clang` stays a hard user
   dependency — it remains the documented fallback if the
   native lane stalls.
2. **LIR + linear-scan regalloc + peephole by default** — the
   fastest emit path available (single pass, no graph coloring),
   optimized for build and dev-loop performance. The pipeline
   reserves an opt-tier seam so a future higher-optimization
   release mode (better allocation / instruction selection) is
   not designed out — runtime performance headroom stays open
   without taxing the default emit.
3. **x86_64 + ELF on Linux is the primary target** — CI runners
   and dev machines are linux-x64; SysV AMD64 is the
   best-documented ABI; ELF is the simplest of the three object
   formats; `ld` is always present. This wins over an
   AArch64-first ordering (fixed-width encoding is easier) —
   a working lane on the primary dev platform gates everything
   downstream.
4. **Debug info deferred until all 6 targets pass** — DWARF and
   CodeView arrive as a dedicated phase after the correctness
   matrix is green; zero emit cost by default and the fixpoint
   story does not need it.
5. **Bundled lld is required in the Windows phase, not a
   follow-up** — ELF/Mach-O phases use the host linker
   (`ld`/`ld64`, always present), but Windows has no ubiquitous
   system linker and windows-arm64 has no GitHub-hosted runner
   (cross-emission + cross-link required). `lld`/`lld-link`
   therefore lands with COFF/Win64 support rather than in
   Phase 5.
6. **Suspension lowering is reimplemented at machine level** —
   the frame+poll contract (ADR-0013 fork #2: `RtPoll` ABI,
   `RT_READY`/`RT_PENDING`/`RT_CANCEL`, rt.c executor unchanged)
   is the semantic contract; the native lane lowers susp fns to
   the same protocol rather than introducing a second executor
   model. If it proves too deep for its phase, susp support
   phase-gates behind a C-lane fallback diagnostic rather than
   slipping the milestone.
7. **The C lane stays the differential oracle** — every native-
   emitted object is validated against the `--emit c` path; the
   byte-identical emit fixpoint (ADR-0006) extends to object
   output as a determinism gate (same input → same `.o` bytes).
8. **Phase 5 packaging covers all platforms** — PKGBUILD +
   Homebrew + WinGet manifests ship with the 6-target release
   matrix; deb/rpm deferred to a follow-up issue.

## Consequences

- The emit seam widens from `CkRes -> str` to `CkRes -> bytes`;
  LIR/regalloc/encoder/writer are new packages under
  `bootstrap/codegen/native/` with the driver dispatch folding
  in per ADR-0005.
- Largest single correctness surface in the project's history —
  the x86_64 encoder (REX/ModRM/SIB variable-length) and three
  C ABIs (SysV, AAPCS64/Apple-ARM64, Win64 shadow space) carry
  the highest bug density; differential testing against the C
  lane is the primary mitigation.
- `cc` stops being required for *users* of emitted binaries on
  the supported matrix; it remains required to build `oxl`
  itself until the lane self-hosts (Phase 4 fixpoint).
- windows-arm64 support is bounded by cross-link and
  no-hosted-runner validation — its CI evidence is cross-
  emission + artifact checks, not a native run.
- Debug info is explicitly out of the correctness matrix —
  native-lane debugging before the DWARF/PDB phase is
  disassembly + the C-lane oracle.

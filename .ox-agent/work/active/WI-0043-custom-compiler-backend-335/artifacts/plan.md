# WI-0043 plan — custom native machine-code backend (milestone)

Spec: `artifacts/spec.md` (this WI). Decisions: ADR-0027 (direction
+ forks), ADR-0028 (precompiled runtime archive). Recon:
`context/references/native-backend-recon.md`.

The milestone decomposes into five sequential phase WIs (ids
allocated serially in this worktree). Each phase runs its own
pipeline and ships as its own PR set — the issue's roadmap maps
1:1 onto them. Debug info is a follow-up WI after the matrix is
green, not a phase here.

## Phases

- **P1 → WI-0044: LIR + linear-scan allocator**
  `bootstrap/codegen/native/` skeleton: LIR types + `CkRes`
  lowering, linear-scan regalloc, frame layout. No codegen.
  Gate: differential LIR-level tests green; package compiles in
  all three existing lanes.
- **P2 → WI-0045: x86_64 + ELF end-to-end** (primary target)
  x86_64 encoder (REX/ModR/M/SIB), ELF writer, SysV ABI edge,
  host `ld` link stage, `liboxlrt.a` build in `scripts/stage0.sh`,
  `--target native` + `--emit-obj`/`--emit-only` driver surface.
  Susp lowering to the frame+poll contract — or the spec's
  fallback diag if it slips.
  Gate: full `tests/run.sh` corpus green under the native lane
  on linux-x64 + differential oracle vs `--emit c` clean +
  byte-identical objects across two hosts.
- **P3 → WI-0046: AArch64 + Mach-O/ELF**
  AArch64 encoder, Mach-O writer, Apple-ARM64 + AAPCS64 edges,
  ad-hoc codesign handling.
  Gate: native lane green on macos-arm64 runner; cross-ISA
  parity fixtures.
- **P4 → WI-0047: COFF/PE + Windows ABIs + bundled lld**
  COFF writer, Win64 shadow-space + Windows-ARM64 edges,
  `lld`/`lld-link` bundling (REQUIRED here per IN-0020 — no
  ubiquitous Windows linker; windows-arm64 needs cross-link).
  Gate: green on windows-x64 runner; windows-arm64 archive
  produced by cross-link + artifact-verified.
- **P5 → WI-0048: release matrix + packaging**
  6-archive matrix (tar.gz×4, zip×2) with `oxl` + per-target
  `liboxlrt.a`/`oxlrt.lib` + `rt.h` + LICENSE, SHA256SUMS.txt,
  PKGBUILD + Homebrew + WinGet manifests.
  Gate: tagged release attaches all artifacts; clean-machine
  linux-x64 install builds hello-world with no `cc`.
- **Follow-up WI (unscheduled)**: DWARF/CodeView debug info —
  filed once the 6-target matrix is green.

## Dependencies

```
WI-0044 ──> WI-0045 ──> WI-0046 ──> WI-0047 ──> WI-0048
   LIR/alloc   first lane   second ISA  third OS+lld   release
```

Strictly sequential — each phase extends the previous one's
machinery (encoders share LIR, writers share deterministic-emission
helpers, the matrix packages all of it). No parallelism offered:
a second encoder before the first lane is green has no oracle.

## Cross-cutting gates

- Every phase lands with `tests/run.sh` green and its own
  spec's covers: reconciliation clean.
- Byte-determinism (ADR-0006 extended): same `CkRes` + triple →
  identical object bytes, enforced from P2 onward.
- The C lane stays default and untouched as reference/fallback
  throughout; the native lane is opt-in until a later decision
  flips the default.
- Test sections respect ADR-0023 telemetry/budget conventions.

## Risks carried from spec

- x86_64 encoder complexity is front-loaded into P2 on purpose
  (primary target gates everything).
- Susp lowering is the slip candidate in P2 — fallback diag
  keeps the phase shippable.
- Cross-target evidence for 3 of 6 targets is determinism +
  archive checks, not native runs — documented limitation.

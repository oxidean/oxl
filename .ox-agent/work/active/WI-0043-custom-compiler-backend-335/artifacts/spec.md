---
covers:
  - bootstrap/codegen/native/**
  - bootstrap/codegen/**
  - cmd/oxl/**
  - runtime/**
  - tests/**
  - .github/workflows/**
  - docs/specs/2026-12-11-native-backend/**
---
# Spec — custom native machine-code backend (issue #335, milestone)

Status: draft for review

## Problem

Every native build today pays the C-lane tax: `codegen -> C text ->
cc -> link`. `cc` is a hard external dependency for users, a
serializing frontend on every compile, and the reason `oxl`
cannot ship as a zero-setup toolchain. The LLVM lane proved the
emit seam but trades `cc` for a `clang >= 15` gate — an even
heavier external dependency.

Issue #335 asks for a self-hosted native backend: oxl emits
relocatable objects directly, links them against a precompiled
runtime archive, and ships a 6-target release matrix — with the
C lane retained as portable fallback and correctness oracle.

## Direction (ADR-0027 — all forks resolved)

`CkRes -> LIR -> linear-scan regalloc -> ISA encoder -> object
writer (ELF/Mach-O/COFF) -> linker`. Three decoupled layers keep
the matrix at 2 ISAs + 3 OSes, not 6 generators:

- **Target-independent layer**: LIR (flat three-address code,
  virtual registers, basic blocks) lowered from checked AST;
  fast linear-scan register allocator mapping vregs to physical
  registers + stack slots.
- **Instruction encoders** (per ISA): AArch64 fixed-width;
  x86_64 variable-length (REX + ModR/M + SIB).
- **Object writers + ABI edges** (per OS): ELF/SysV AMD64 +
  AAPCS64, Mach-O/SysV + Apple-ARM64, COFF/PE/Win64 +
  Windows-ARM64. Platform ABI rules live strictly at `extern`
  and `rt_*` call edges — oxl-internal calling convention is
  unified per ISA across OSes.

Decided dispositions (IN-0020):

- Primary dev target: **x86_64 + ELF on Linux** (dev hosts + CI
  are linux-x64; SysV best-documented; ELF simplest writer).
- Debug info: **deferred** until all 6 targets pass — a
  dedicated DWARF/CodeView phase follows the green matrix.
- Linker: **host linker for ELF/Mach-O phases; bundled
  `lld`/`lld-link` required in the Windows phase** — no
  ubiquitous Windows system linker exists, and windows-arm64
  needs cross-linking (no hosted runner).
- Packaging: **PKGBUILD + Homebrew + WinGet manifests** in the
  release phase; deb/rpm deferred to a follow-up issue.
- Opt tier: **linear-scan + peephole is the default emit path**
  (fastest build/dev loop); the pipeline reserves a seam for a
  future higher-optimization release mode.

## Module layout

New packages in the bootstrap module, mirroring the existing
lane layout (`bootstrap/codegen/{codegen,js,llvm}.oxl`):

    bootstrap/codegen/native/        package native — lane driver
    bootstrap/codegen/native/lir.oxl     LIR types + lowering
    bootstrap/codegen/native/regalloc.oxl linear-scan allocator
    bootstrap/codegen/native/x64.oxl     x86_64 encoder
    bootstrap/codegen/native/arm64.oxl   AArch64 encoder
    bootstrap/codegen/native/elf.oxl     ELF object writer
    bootstrap/codegen/native/macho.oxl   Mach-O object writer
    bootstrap/codegen/native/coff.oxl    COFF/PE object writer
    bootstrap/codegen/native/abi.oxl     SysV/AAPCS64/Win64 edge lowering
    bootstrap/codegen/native/objfmt.oxl  deterministic-emission helpers
    cmd/oxl/                           driver: --target native + link stage
    scripts/ + .github/workflows/      release matrix + packaging

The dev driver `bootstrap/cmd/codegen` gains `--emit obj` beside
`--emit c|js|llvm` for fixpoint/inspection. Lane selection stays
in `target_lane()` + `compile_res()` per ADR-0005 (driver
monolith — no side tool).

## Contracts

### Emit seam

- `emit_native(r: CkRes, testm: bool, only: str) -> bytes` — the
  first non-text emit artifact. Downstream the driver stages
  `.o`/`.obj` into the same private scratch-dir flow
  (`mk_scratch_dir`) and invokes a *linker*, never a compiler.
- Byte-deterministic emission: same `CkRes` + target triple →
  identical object bytes (stable section/symbol ordering, no
  timestamps, no host-dependent content). This extends the
  ADR-0006 fixpoint gate to the binary artifact: the release's
  cross-built `oxl` must emit byte-identical objects for the
  same source on every producing host.

### LIR + allocation

- LIR covers the full monomorphized `CkRes` surface the C lane
  emits: arithmetic (wrap-on-overflow `int`, IEEE-754 `float`,
  unsigned `byte`), load/store/address-of, branches/switches,
  direct/indirect calls, multi-return via the lane's ret-struct
  convention, enum layout (`{tag, pad, payload}`), susp frames.
- Linear-scan allocation with stack-slot spilling; caller/
  callee-saved sets per ABI; frame layout keeps `rt_*` edge
  calls on the platform stack-alignment rule (16-byte at every
  call site — SysV, Apple-ARM64, and Win64 alike).
- Boundary types carry `rt.h` field-for-field layouts at
  explicit widths (`OxlStr`, `RtSlice`, `RtFnv`, `RtIface`,
  `RtFrame` header) — the same firewall ADR-0013 fork #4 set:
  layout equivalence is argued from explicit field lists, never
  assumed from C.

### Suspension

- susp fns lower to the existing frame+poll contract
  (`o_frm_*`/`o_poll_*`/`RtPoll` — `RT_READY`/`RT_PENDING`/
  `RT_CANCEL`) driven by rt.c's executor unchanged; no second
  executor model. If the lowering can't meet its phase gate, a
  native-lane build of susp code emits a C-lane fallback
  diagnostic — never a silent miscompile.

### Link stage

- Object links against the target's precompiled runtime
  archive (`liboxlrt.a` / `oxlrt.lib`) plus scanned conditional
  system libs (sqlite/net/math/crypto — the same emitted-
  reference scan the C lane uses). `rt.c` is no longer compiled
  per-build in the native lane; the archive is built per target
  in the release pipeline (and by `scripts/stage0.sh` locally).
- ELF/Mach-O phases invoke `ld`/`ld64`/`lld` discovered on PATH
  (`LANG_LD` env override, mirroring `LANG_CC`). The Windows
  phase requires a bundled/installed `lld-link` — documented in
  the error message when absent.
- macOS arm64 outputs satisfy the ad-hoc `codesign` requirement
  (linker-applied `-` signing or explicit `codesign -s -`).

### Driver surface

- `oxl build|run|test --target native` selects the lane;
  `--target native` remains available explicitly while the C
  lane keeps its current `--target` value as the portable
  fallback (default flip is a separate, later decision — not
  this milestone).
- `--emit-obj` keeps the staged object for inspection;
  `--emit-only` skips the link. `--triple` selects cross-target
  object emission (cross-*link* depends on available linker —
  lld on any host; host linkers only for same-OS targets).

### Testing

- The lane slots into `tests/run.sh` as another lane slug —
  the full suite corpus passes under the native lane on its
  primary target, alongside the C-lane run (parity gate).
- Differential oracle: a corpus of programs is compiled by both
  `--emit c` and the native lane; outputs + exit codes must
  match byte-for-byte. This is the primary correctness gate for
  the encoder/regalloc (highest bug-density components per the
  risk assessment).
- New sections respect ADR-0023 telemetry/budget conventions
  (`sect()` markers, wall-budget).

### Release matrix

Each tagged release attaches:

- `oxl-linux-x86_64.tar.gz`, `oxl-linux-aarch64.tar.gz`,
  `oxl-darwin-x86_64.tar.gz`, `oxl-darwin-aarch64.tar.gz`,
  `oxl-windows-x86_64.zip`, `oxl-windows-aarch64.zip` — each
  containing `oxl`, the target's `liboxlrt.a`/`oxlrt.lib`,
  `rt.h`, `LICENSE`.
- `SHA256SUMS.txt` covering all archives.
- `PKGBUILD` (pinned version + sha256 for x86_64/aarch64),
  Homebrew formula, and WinGet manifests generated from the
  same matrix artifacts.

Targets without hosted runners (linux-aarch64, darwin-x86_64,
windows-aarch64) are produced by cross-emission + lld
cross-link; their CI evidence is object determinism + archive
contents, not a native run — stated plainly in the workflow.

## Phases (each a child WI — ADR-0004 precedent)

1. **LIR + linear-scan allocator** — LIR definition, lowering
   from `CkRes`, allocator + frame layout. Acceptance:
   differential LIR-level tests pass; no codegen yet.
2. **x86_64 + ELF end-to-end on Linux** — encoder, ELF writer,
   SysV edge, host link, runtime archive build. Acceptance:
   full `tests/run.sh` corpus green under the native lane on
   linux-x64; differential oracle vs `--emit c` clean;
   byte-identical objects across two build hosts.
   `--target native` flag lands here (non-default).
3. **AArch64 encoder + Mach-O/ELF on macOS+Linux** — second
   ISA, Apple-ARM64 ABI + ad-hoc signing. Acceptance: native
   lane green on macos-arm64 runner; cross-ISA parity on
   linux-x64 hosts.
4. **COFF/PE + Win64/Windows-ARM64 + lld bundling** — COFF
   writer, Win64 shadow-space ABI, bundled `lld`/`lld-link`.
   Acceptance: native lane green on windows-x64 runner;
   windows-arm64 archive produced by cross-link and
   artifact-verified.
5. **Release matrix + packaging** — 6-archive matrix, runtime
   archives per target, SHA256SUMS, PKGBUILD + Homebrew +
   WinGet. Acceptance: a tagged release attaches all artifacts;
   a clean-machine install of the linux-x64 archive builds a
   hello-world with no `cc` installed.

Debug info (DWARF/CodeView) is a **Phase 6 follow-up WI** after
the matrix is green — explicitly out of this milestone's
correctness gate.

## Out of scope

- wasm32 or other ISAs/OSes.
- Flipping the default `--target` away from the C lane.
- Replacing the C lane — it remains fallback + oracle.
- libLLVM/LLVM-C bindings of any kind.
- deb/rpm packaging (follow-up issue).
- DWARF/PDB debug info (dedicated follow-up WI).

## Risks

- **Encoder correctness** (highest density): x86_64 REX/ModR/M/
  SIB variable-length encoding — mitigated by the differential
  oracle + byte-determinism gate.
- **Susp lowering** is the subtlest semantic surface — the
  frame+poll contract is pinned to rt.c's executor; phase-gate
  fallback diagnostic if it slips.
- **Register allocator spills/calling-convention edge cases**
  at ABI boundaries — covered by ABI-edge conformance tests
  (extern fns, varargs-free `rt_*` surface, struct returns).
- **Cross-target verification depth** — no hosted runners for
  three targets; determinism + archive checks substitute for
  native runs and the limitation is documented, not hidden.
- **Runtime archive skew** — `liboxlrt.a` must track `rt.c` +
  `rt.h`; the stage0 script builds it beside the snapshot so a
  stale archive fails the same fixpoint-adjacent checks.

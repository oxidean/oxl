---
covers:
  - bootstrap/codegen/native/**
  - cmd/oxl/**
  - runtime/**
  - scripts/**
  - tests/**
  - .github/workflows/**
---
# Spec — phase 3: AArch64 + Mach-O/ELF (WI-0046)

Status: draft for review
Upstream: WI-0043 spec.md (milestone) §phase 3; ADR-0027/29/30/31;
ADR-0033 (susp inheritance); ADR-0034 (this phase's axis split);
discovery + brainstorm in this WI's artifacts.

## Problem

The native lane emits x86_64+ELF only — `main.oxl:398-427`
hardcodes `x86.x86_regfile()` + `x86.encode_prog` and refuses
non-x86_64/non-linux `--triple`s loudly. Phase 3 adds the second
ISA and second OS: AArch64 fixed-width encoding plus Mach-O
objects for Apple-ARM64, keeping the three-layer split
(LIR → ISA encoder → OS writer) the milestone spec pins.

## Scope

### In

- **`native/arm64/` encoder** — AArch64 emission over the same
  post-alloc LIR + `locs[]` vreg→preg contract: fixed-width insn
  forms, x9-x15 scratch (x16/x17 reserved — linker-veneer regs,
  r10/r11 analogue but unusable across calls), x29/x30 frame
  record (`stp`/`ldp`), conditional branches, ADRP+ADD symbol
  addressing, SysV↔AAPCS64 parity of observable behavior.
- **`arm64` RegSpec table** — caller-saved x0-x18 class ordering
  per AAPCS64, callee-saved x19-x28, fp regs v0-v31 (v8-v15 low-64
  callee-saved per ABI); `verify_lir`'s parameterized clobber
  check applies unchanged (ADR-0031).
- **AAPCS64 ABI edge** — marshalling tables beside the encoder's
  call dispatch (x0-x7 gp, v0-v7 fp, stack overflow, x8 sret
  pointer; 16-byte sp alignment at every call site — the shared
  cross-ABI invariant).
- **`aarch64-linux-gnu` object emission** — ELF writer gains an
  e_machine parameter (`EM_AARCH64`) + `R_AARCH64_*` reloc codes;
  driver `--triple` accepts the spelling; `--emit-obj`/`--emit-only`
  work for inspection.
- **`native/macho.oxl`** — deterministic Mach-O writer:
  MH_MAGIC_64, `LC_SEGMENT_64` sections, nlist symtab (sorted, no
  timestamps — ADR-0006), `ARM64_RELOC_*` entries incl. paired
  PAGE21+PAGEOFF12 via the adjacency convention (ADR-0034).
- **Darwin link path** — host `ld64`/`ld` discovery (`LANG_LD`
  override), SDK probe (`xcrun --show-sdk-path`/`SDKROOT`),
  `-lSystem` + `-platform_version`; ad-hoc codesign verified on
  the runner (linker-applied for arm64 or explicit `codesign -s -`
  in the same change).
- **Per-target runtime archive** — `scripts/stage0.sh` gains the
  target parameter for `liboxlrt.a` so darwin-arm64 (and
  linux-aarch64 where cc supports it) archives exist.
- **Driver surface** — `--triple {aarch64,arm64}-linux-gnu`,
  `{aarch64,arm64}-apple-darwin` accepted; host-default when
  spelled `--triple native` or omitted on a matching host; other
  spellings refuse loudly (existing phase-2 refusal shape).
- **Susp inheritance (ADR-0033)** — the arm64 encoder handles
  whatever susp ops the x86 lane encodes at this phase's start
  and carves the rest per-ISA with the same loud-diag contract.
- **CI** — macos-arm64 leg runs the native-lane corpus for real;
  linux leg gains aarch64 cross-emit determinism (byte-identical
  objects across producing hosts) as the run evidence where no
  runner exists — documented limitation per milestone spec.

### Out

- Win64/COFF (WI-0047), release matrix (WI-0048), debug info
  (post-matrix follow-up WI).
- linux-aarch64 *execution* (no runner; determinism+archive is
  the evidence — stated plainly).
- A shared ABI-grammar module (deferred to WI-0047's third data
  point — ADR-0034).
- `k_swt` jump tables on arm64 (inherits x86's carve posture
  unless the op lands for other reasons first).

## Contracts

- **Lane selection**: `main.oxl` target resolution picks
  `arm64` RegSpec + `arm64` encoder + ELF/Mach-O writer per
  triple; unresolvable targets keep refusing loudly — never a
  silent host-object emit.
- **ObjImage/Reloc**: `typ` carries writer-scoped codes
  (ADR-0034); writers validate codes against the selected
  machine — a mismatched code is a diagnostic, not a wrong reloc.
- **ABI edges**: platform ABI only at `extern`/`rt_*` call
  edges; the oxl-internal convention is unified per ISA across
  OSes (WI-0043 spec binding). AAPCS64 arg rules live solely in
  the arm64 marshalling table.
- **Determinism**: same `CkRes` + triple → identical object bytes
  on every host (sorted symtab, no timestamps, deterministic UUID
  handling on the Mach-O/link path — verified, not assumed).
- **Executor/ABI**: `verify_lir` keeps its ABI-parameterized
  clobber assertion via the arm64 RegFile's caller-saved prefix —
  no per-ISA verifier fork (ADR-0031).

## Acceptance

1. `oxl build/run/test --target native --triple aarch64-linux-gnu`
   emits valid `EM_AARCH64` objects on linux-x64 hosts —
   byte-identical across two producing hosts (determinism gate),
   `readelf -h`/`--relocs` verified in run.sh.
2. `--triple aarch64-apple-darwin` emits valid Mach-O objects
   deterministically; on the macos-arm64 runner the full
   `tests/run.sh` corpus passes under the native lane
   (differential oracle vs `--emit c` byte-clean), producing a
   runnable signed binary.
3. `native_carve.txt` accounting stays honest per ADR-0033 —
   susp ops unencoded on arm64 tag loudly, never trap silently.
4. Stage0 snapshot regenerates at fixpoint; `git diff --check`
   clean; every new run.sh section respects ADR-0023 budgets.

## Phases (implementation stages)

- **P3.1 arm64 RegFile + encoder skeleton + ELF aarch64** —
  RegSpec table, prologue/frame shape, straight-line ops,
  `EM_AARCH64` + `R_AARCH64_*`; gate = deterministic
  `aarch64-linux-gnu` objects.
- **P3.2 call marshalling + extern edge** — AAPCS64 tables,
  sret/retk2 parity with SysV conventions, `rt_*` calls;
  gate = parity fixtures vs x86 emit on the corpus.
- **P3.3 Mach-O writer** — object emission for darwin;
  gate = deterministic `mach-o` objects + `otool`/`nm` verified.
- **P3.4 darwin link + codesign + CI leg** — ld64 path, SDK
  probe, ad-hoc signing verification, macos-arm64 run.sh leg.
- **P3.5 susp inheritance + sweep** — arm64 encodes the landed
  susp surface or tags per-ISA carve; snapshot fixpoint; docs.

## Risks

- **Encoder correctness density** (same class as WI-0045's x86 —
  mitigated by the differential oracle + byte determinism).
- **ADRP+ADD/PIC addressing subtleties** — Mach-O PIC rules
  differ from ELF's; the paired-reloc adjacency convention is
  the enforcement point.
- **Codesign assumptions** — verified on the runner, not assumed
  (the test asserts a runnable binary).
- **Cross-target evidence depth** — linux-aarch64's run evidence
  is determinism + archive contents only; documented limitation
  carried from the milestone spec.
- **RegFile ordering** — AAPCS64 caller/callee-saved split is
  ABI-pinned; the ordering inside `rf.gp` controls allocation
  preference, reviewed against the ABI list at implementation.

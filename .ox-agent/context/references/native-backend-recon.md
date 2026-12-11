# Recon: native machine-code backend (issue #335 / WI-0043)

Scope: a third native emit lane producing relocatable objects directly
(no C text, no external compiler), for x86_64 + AArch64 across
Linux/macOS/Windows, plus a 6-target release matrix.

## The emit seam today

`cmd/oxl/main.oxl` drives every lane through the same shape:

```
check.check_src -> CkRes -> compile_res() -> codegen.emit*(r, testm, only) -> str
    -> emit_and_<lane>() -> scratch dir -> external tool -> exec
```

- `--target <v>` validated early by `target_lane()`; today `"js"` and
  `"llvm"` select lanes, anything else is "native" (the C lane).
  Adding `--target native-mach` (or making native object emit the
  default native lane) is a `target_lane()` + `compile_res()` branch.
- `codegen.emit` / `emit_js` / `emit_llvm` are pure `CkRes -> str`
  functions in `bootstrap/codegen/{codegen,js,llvm}.oxl`
  (6951 / 4007 / 7936 lines). The dev driver
  `bootstrap/cmd/codegen` exposes them via `--emit c|js|llvm` for
  fixpoint testing.
- The C and LLVM lanes share the downstream contract: textual output
  staged into a private scratch dir (`mk_scratch_dir`), then an
  external toolchain invocation (`pick_cc`/`pick_clang`, LANG_CC /
  LANG_CLANG env overrides), linking `runtime/rt.c` compiled fresh
  each build plus conditional libs (sqlite/net/math/crypto scanned
  from emitted text).

## Where the native lane breaks the seam

1. **Binary, not text.** `emit_*` returns `str` and `stage_c` writes
   text files. Object emit needs a byte-buffer path —
   `CkRes -> LIR -> regalloc -> encode -> write .o/.obj` — the first
   non-text emit artifact in the tree.
2. **No compiler frontend.** `emit_and_cc` hands compile+link to
   `cc`; a native lane emits the object itself and invokes only a
   *linker* (`ld`/`lld`/`link.exe`) — open question #3 (bundled lld
   vs host linker) lands here.
3. **Runtime becomes a precompiled archive.** Today `rt.c` is
   compiled per-build beside the emitted C. The issue's archive
   layout (`liboxlrt.a`/`oxlrt.lib` shipped in the bundle) means the
   release pipeline must pre-build the runtime per target — a new
   artifact type the current release flow (docs-manifest + stage0
   snapshot only) has never produced.
4. **ABI isolation boundary.** ADR-0013 already resolved the oxl
   internal call-convention question for LLVM (own `%o_*` ABI, C ABI
   only at `rt_*`/extern edges); the same split applies — internal
   convention is ours to pick per-ISA, C ABI conformance needed only
   at the `rt_*` + extern fn surface.

## Reuse surface (what the native lane inherits free)

- `CkRes` + monomorphized items — same input as all lanes.
- Susp/executor contract: ADR-0013 kept poll machines (`o_frm_*` /
  `o_poll_*` / `RtPoll`) shared; a native lane must implement the
  same frame+poll lowering or suspend fns can't run (the rt.c
  executor protocol is the semantic contract — scope/trap/chan
  machinery depends on it).
- G1 reachability/token-walk scan drives `--gc-sections`-style
  pruning — works on any emitted symbol namespace.
- `--emit-only` gate shape already separates emit from toolchain
  invocation; test harness can reuse it for object-without-link.

## Prior art & constraints of record

- ADR-0005 driver-monolith: driver stays one binary — new lane
  folds into `cmd/oxl`, not a side tool.
- ADR-0006 seed-and-fixpoint: every emit lane needs a byte-stable
  fixpoint story; object emit will need deterministic output
  (stable section ordering, no timestamps) to keep a comparable
  gate.
- ADR-0013: textual-IR-over-libLLVM precedent — the org rejected
  link-time external deps; a native lane written in oxl satisfies
  the same "standalone toolchain" principle even better (no clang
  floor ≥15 check like `pick_clang`).
- ADR-0023 starved-runner-test-budgets: new test sections must
  respect the telemetry/budget conventions just merged for #345.
- interfaces.md (language-principles): codegen seam was chosen
  explicitly to avoid external gates — host-linker dependency is
  weaker than a compiler dependency but still a gate; bundling lld
  is the zero-setup alternative (open question #3).

## Test/CI implications

- Parity gate: same `tests/run.sh` corpus must pass per-lane —
  the lane-list mechanics (`tbsrc`/`rb` slugs) already parameterize
  stdlib tests over lanes; a native lane slots in as another lane.
- Cross-compile CI: GitHub runners give linux-x64, macos-arm64,
  windows-x64 natively; linux-arm64 + windows-arm64 + darwin-x64
  need cross-emission (object emit + cross-link) or QEMU — the
  release matrix (6 targets) is the forcing function.
- macOS arm64 requires ad-hoc `codesign` (or linker `-` handling);
  Windows needs COFF + Win64 shadow-space ABI at the rt_* edge.

## Release pipeline gap

Current `release.yml` produces version bump + docs manifest only.
Issue asks for: 6-archive matrix (tar.gz×4, zip×2), each with
`oxl` + `liboxlrt.a`/`oxlrt.lib` + `rt.h` + LICENSE, plus
SHA256SUMS.txt and a generated PKGBUILD. All new machinery.

## Scale call

This is milestone-scale (5 phases in the issue). Brainstorm should
decide: one WI riding all stages, or a milestone decomposed into
per-phase WIs (org precedent for milestone-scale was ADR-0004
milestone-T scope + phase roadmap). Recommend decomposition —
each phase ships independently verifiable value (LIR+regalloc →
first ISA end-to-end → second ISA → OS ABIs → release CI).

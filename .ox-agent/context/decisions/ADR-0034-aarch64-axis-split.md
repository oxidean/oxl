# ADR-0034: phase-3 axis split — encoder before writer; writer-scoped reloc codes; per-ISA ABI tables; host ld64

Status: accepted (WI-0046) — 2026-12-15

## Decision

WI-0046 lands AArch64 + Mach-O in the order
**`aarch64-linux-gnu` → `aarch64-apple-darwin`**: the arm64
encoder is gated first behind the existing ELF writer/link/test
path; the Mach-O writer + darwin link path land second and get
their real-run gate on the macos-arm64 CI leg.

Supporting bindings:

- **`native.Reloc.typ` stays a writer-scoped int** — the encoder
  emits the codes its writer expects (`R_AARCH64_*` for ELF,
  `ARM64_RELOC_*` for Mach-O); the ELF writer gains an e_machine
  parameter and validates codes against the selected machine.
- **Mach-O paired relocations** (PAGE21+PAGEOFF12) are emitted as
  adjacent `Reloc` entries; the writer asserts the pairing. No
  ObjImage schema change.
- **AAPCS64 marshalling lives beside the arm64 encoder's call
  dispatch** — its own arg/classification tables (x0-x7, v0-v7,
  stack overflow, x8 sret). The shared 16-byte sp-alignment
  invariant keeps `verify_lir`'s parameterized clobber check as
  the enforcement point (ADR-0031). Factoring an ABI-grammar
  module is deferred to WI-0047's third data point.
- **Darwin link uses the host `ld64`/`ld` + SDK probe**
  (`xcrun --show-sdk-path`/`SDKROOT`, `-lSystem`,
  `-platform_version`); `LANG_LD` override applies. Ad-hoc
  codesign is a verify-at-implementation item — the test asserts a
  runnable binary, so if the linker's implicit `-` signing is
  insufficient an explicit `codesign -s -` step lands in the same
  change.
- **Susp inheritance per ADR-0033** — the arm64 encoder handles
  whatever susp ops the x86 lane supports at its start and carves
  the rest per-ISA with the same loud-diag contract.
- **x16/x17 reserved** (linker-veneer regs — the r10/r11 analogue
  but unusable across calls); encoder scratch comes from x9-x15.

## Consequences

- The first arm64 correctness evidence is byte-determinism across
  hosts (no aarch64 runner) — the limitation is documented in the
  spec and the run evidence is honest about depth.
- WI-0047 inherits: paired-reloc adjacency convention, per-ISA
  ABI table precedent, and the "encoder first, writer second"
  staging shape (COFF + Win64 will mirror it).
- `macho.oxl` ships deterministic output (sorted nlist, no
  timestamps, deterministic UUID handling) under the same
  ADR-0006 gate as ELF.

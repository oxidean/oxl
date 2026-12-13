# WI-0045 implementation log

## Status: implementing — P2.1/P2.2 committed, P2.3 partially landed

Branch `wi-0045-elf-e2e` (worktree `oxl-w335-p2`).

### Landed

- **P2.1** (`536dbf4`): ELF64 relocatable writer (`native/elf.oxl`).
- **P2.2** (`1976535`): `native/x86/enc.oxl` + `reg.oxl` — REX/ModRM/SIB
  emitters, SysV arg marshalling, prologue/epilogue, spill/reload,
  bra/brc fixups, ObjImage + R_X86_64_PC32 reloc plumbing. Allocator:
  `xcall` intervals bind callee-saved/spill across calls; dead-param
  entry locations via hasparm/parmreg/parmstk; frame_layout covers the
  sparse slot map; `verify_lir` gains the ADR-0031 call-clobber
  assertion (verified non-vacuous by disabling the restriction).
  Aggregate params encode their bound slot; prologue rep-movsb copies.
  `tests/native_x86_test.oxl` (8 tests) + `tests/x86drv.oxl` wired into
  run.sh with readelf/objdump gates.
- **P2.3 (partial)** (`c323f6f`): `x_call` — direct `e8`+PC32 reloc and
  `calli` via r10 `ff /2`; gp/xmm/stack-tail marshalling is
  cycle-safe (push-all-then-pop); `dstdead` exempts call kinds;
  callv/susp/defer/swt emit `ud2` loudly. `test_x86_call` added.

### Remaining

- P2.3 tail: `callv` (vtab dispatch), `swt` jump tables, f64 const-pool
  hardening (fimm currently materializes imm64 — see enc.oxl:506
  comment).
- P2.4: susp ops (frame layout must match rt.c; fork-6 escape per plan
  allows deferring the susp remainder as its own WI).
- P2.5: `liboxlrt.a` + `ld` link path in stage0/toolchain.
- P2.6: driver wiring `--target native` + stage0 snapshot regen (note:
  `native/x86` is not yet imported by cmd/oxl, so the snapshot does not
  cover enc.oxl — regen once the driver wires it).

### Verification notes

- Seed: `bash scripts/stage0.sh` → `target/oxl` (installed oxl v0.12.7
  is too old — no `build --test`, missing rt_host_arch).
- Regenerate snapshot: `OXL=target/oxl bash scripts/stage0.sh emit`.
- Fixture encodes: `target/oxl build tests/x86drv.oxl -o /tmp/d` then
  `/tmp/d /tmp/x.o` (fixture is hardcoded `spill.oxl`).
- Dev-driver LIR+alloc dumps: `target/oxl build
  bootstrap/cmd/codegen -o /tmp/cg`, then
  `/tmp/cg --emit lir-alloc bootstrap/codegen/native/testdata/<f>.oxl`.
- Full-suite prefix (self-build fixpoint through the x86 section):
  `head -383 tests/run.sh > tests/.run-prefix.sh && bash
  tests/.run-prefix.sh "$PWD/target/oxl"`.

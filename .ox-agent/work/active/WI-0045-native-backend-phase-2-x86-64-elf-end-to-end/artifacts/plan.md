# WI-0045 plan — x86_64 + ELF end-to-end

Contracts C1–C7 from spec.md. Order keeps every commit testable;
each stage lands behind its own verification before the next
builds on it.

## Stage P2.1 — ELF writer + ObjImage (C2)

- `native/elf/elf.oxl`: ELF64 header, section headers,
  `.text .rodata .rela.text .symtab .strtab .shstrtab`; sorted
  symtab; deterministic byte output.
- `native/obj.oxl` (or inside elf pkg): `ObjImage` = text bytes
  per fn + rodata blob + symbol/reloc records — the encoder's
  product type the writer consumes.
- Tests: `native_elf_test` — golden header fields, section
  offsets/alignment, symtab ordering, reloc entries on
  hand-built ObjImage; double-write `cmp` for determinism.
  `readelf -h/-S/-s/-r` on a produced file as a suite check.

## Stage P2.2 — x86-64 encoder core (C1 part 1)

- `native/x86/enc.oxl`: REX/ModRM/SIB emitters, imm widths,
  rel32 fixup records feeding the reloc table.
- Op coverage part 1: imm/fimm, mov, bin (add/sub/imul/and/or/
  xor/shl/shr/sar), cmp, un, ld/st, lea/leag, ret, copy —
  the scalar straight-line set.
- `native/x86/reg.oxl`: pN→phys binding (caller-saved first,
  then callee-saved with prologue accounting); frame layout
  `[rbp-off]` slots honoring Alloc frame size; prologue/
  epilogue emission.
- `verify_lir` clobber assertion (ADR-0031) lands here — it
  gates everything above it.
- Tests: `native_x86_test` golden bytes per instruction form
  (reg-reg, reg-imm8/32, [rbp-off], rip-relative lea, setcc,
  push/pop, ret); a fixture lowered+encoded+`objdump -d`
  compared where objdump exists.

## Stage P2.3 — control flow + calls (C1 part 2)

- bra/brc/swt (jmp rel32, jcc, cmp+jmp table via `.rodata`
  jump entries or cmp chains per LIR form), call/calli/callv
  (rel32 + indirect through reg), stack-align discipline at
  call sites, fimm/fbin via SSE2 + rodata f64 consts.
- spill/reload ops as real loads/stores against frame slots.
- Tests: ctrl/match/spill fixtures emit; corpus-shape programs
  through the encoder into `.o` (link manually in test to run:
  `ld` + crt on the dev host) — hello-world execution evidence.

## Stage P2.4 — susp ops (C1 part 3, fork-6 gate)

- k_frame/k_deferp/k_deferr/k_clos lowering to RtPoll: frame
  struct layout identical to the C lane's emitted frame
  (rt.c expects byte-compatible fields), poll/ready/cancel
  edges, closure env capture via `clos`.
- If verification fails in-WI: emit the fork-6 diagnostic for
  susp programs, tag corpus entries, amend spec (ADR-0031
  mechanism), re-file susp remainder as its own WI.

## Stage P2.5 — runtime archive + link path (C3, C4)

- `scripts/stage0.sh`: `target/liboxlrt.a` build (rt.c objs +
  `ar`), deterministic output, doc'd in the emit path.
- `native/link.oxl` or driver-side: crt probe (`-print-file-
  name`, well-known dirs, `LANG_CRT_DIR`), `ld` invocation per
  C4 arg order, conditional-lib needle scan shared with
  emit_and_cc, `LANG_SQLITE_SRC`/`LANG_LDFLAGS` honored.
- Tests: link a stage P2.3 `.o` end-to-end; run.sh section for
  the probe failure diagnostic (cwd without crt + no compiler
  → clean error).

## Stage P2.6 — driver wiring + lane gate (C5, C7)

- `emit_and_native` in main.oxl mirroring emit_and_llvm;
  `--target native`, `--emit-obj`, `--emit-only`, `--triple`
  spelled-target rejection (non-x86_64-linux this phase).
- run.sh: native lane slug over the corpus + differential
  oracle section + `.o` determinism cmp + second-host artifact
  compare wiring in ci.yml (extend existing compare mechanism).
- stage0 snapshot regen (driver gained code) + fmt pass.

## Verification budget

Every stage: new tests pass + prior suite green. Stage gate =
its tests exist AND run.sh wiring lands in the same commit.
Final acceptance per spec §Acceptance.

# WI-0045 spec — native backend phase 2: x86_64 + ELF end-to-end

Upstream: ADR-0027 (direction), ADR-0028 (runtime archive),
ADR-0029 (LIR/regalloc), ADR-0030 (phase-2 bindings), milestone
spec P2 acceptance. Builds on `bootstrap/codegen/native/` from
WI-0044.

## Scope

In: x86-64 encoder, ELF64 relocatable writer, pN→SysV binding,
`ld` link path with layered crt discovery, `liboxlrt.a` build in
stage0, `emit_and_native` driver seam, `--target native` +
`--emit-obj` + `--emit-only` + `--triple`, differential + corpus
gates in tests/run.sh.

Out: AArch64/Mach-O (WI-0046), COFF/Windows/lld (WI-0047), release
matrix/packaging (WI-0048), debug info (phase 6), opt-tier passes
beyond the peephole seam.

## Contracts

### C1 — encoder (`native/x86/`)

`encode(prog: LirProg, a: Alloc) -> ObjImage`: every LirFn ->
machine bytes in a per-fn `.text`-bound buffer. Covers all 26 LIR
kinds except the susp set (see C6). Registers bind caller-saved
first (rax rcx rdx rsi rdi r8 r9 r10 r11) then callee-saved
(rbx r12-r15, prologue save/restore iff bound); xmm0-15 for wf64.
Prologue: `push rbp; mov rbp,rsp; sub rsp,frame` (frame from
Alloc, 16-aligned); epilogue mirrors. Frame slots address
`[rbp-off]`; rodata refs are rel32 to `.LstrN`; calls are rel32
to fn symbols or `rt_*` externs.

`verify_lir` extends: no interval bound to a caller-saved pN may
span a call op (the oracle, not luck, guarantees the ABI split).

### C2 — ELF writer (`native/elf/`)

`write_obj(img: ObjImage) -> []byte`: ET_REL x86-64 object with
`.text .rodata .rela.text .symtab .strtab .shstrtab` (+`.data`
only when lowered). Symbol table: local `.Lstr*`, global fn
symbols, undefined `rt_*` externs (sorted, deterministic).
Relocations R_X86_64_PC32 only. Output is byte-identical across
runs and hosts for identical input.

### C3 — runtime archive

`scripts/stage0.sh` builds `target/liboxlrt.a` from
`runtime/rt.c` (per-object compile + `ar`), beside the snapshot
regen. The driver's native lane errors "liboxlrt.a missing — run
scripts/stage0.sh" when absent; never falls back to compiling
rt.c or to cc.

### C4 — link path

`ld -o out crt1.o crti.o <obj> liboxlrt.a <cond-libs> crtn.o
-dynamic-linker /lib64/ld-linux-x86-64.so.2` (non-PIE). crt
discovery order: `cc|gcc -print-file-name=<name>` when a compiler
answers, then `/usr/lib /usr/lib64 /usr/lib/<triple> /lib64`,
then `LANG_CRT_DIR`. Missing crt -> diagnostic listing searched
paths, exit 1. Conditional libs reuse emit_and_cc's needle scan
on the LIR/rodata symbol set (sqlite/net/math/crypto +
LANG_SQLITE_SRC + LANG_LDFLAGS).

### C5 — driver surface

`oxl build|run|test --target native` selects the lane (C lane
stays default); `--emit-obj` keeps `<out>.o` beside -o;
`--emit-only` writes the object and skips link; `--triple` is
accepted and rejected-with-diagnostic for non-x86_64-linux
targets in this phase (cross-emission machinery is the phase-3+
surface — spelled targets must not silently emit host objects).
Susp-using programs under the native lane get the fork-6
diagnostic, not wrong code.

### C6 — susp carve (contingency)

If the RtPoll frame contract can't verify in-WI: k_deferp/
k_deferr/k_frame/k_clos emit the fallback diagnostic, corpus
entries requiring susp are tagged and skipped by the lane gate,
and the remaining work re-files. The carve requires the spec
amendment + corpus tagging in the same change — no silent skips.

### C7 — tests

- `tests/native_x86_test.oxl`: encoder unit tests — hand-expected
  byte sequences for the minimum instruction set (each op class:
  at least reg-reg, reg-imm, mem forms where legal); ELF writer
  tests — header fields, section layout, symtab sorting,
  relocation records; determinism: same input emits identical
  bytes twice.
- `tests/run.sh`: new lane slug compiles the corpus through
  `--target native`, runs each binary, compares stdout+exit code
  vs the C-lane oracle list byte-exact; a second `.o` double-emit
  `cmp` guards determinism; susp-carved entries (if any) tagged
  explicitly.
- e2e smoke: `hello`/`features`/stdlib-shaped programs build and
  run under the native lane on linux-x64.

## Acceptance

1. `tests/run.sh` green under `--target native` on linux-x64
   (subject to C6 carve if triggered — spec amended in-flight).
2. Differential corpus: outputs + exit codes byte-match `--emit c`.
3. Byte-identical `.o` across two hosts (CI artifact compare).
4. `oxl build --target native` works on a shell without `cc`
   *invoked* (crt probed via dir scan path) — verified locally.
5. No regressions: C lane suite, fixpoint, snapshot freshness
   all still green; stage0 emits archive deterministically.

## Non-goals / explicit boundary

No new ISA, no PIE, no shared objects, no DWARF, no linker
selection beyond `ld`+probe order, no `lld` (phase 4 bundling).

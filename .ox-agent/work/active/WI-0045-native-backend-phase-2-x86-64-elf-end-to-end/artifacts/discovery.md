# WI-0045 discovery — x86_64 + ELF end-to-end

Recon for phase 2 of the native backend milestone (#335). Phase 1
(WI-0044, PR #350) landed the LIR + linear-scan allocator this phase
consumes.

## Input surface (what phase 1 provides)

`bootstrap/codegen/native/` (on wi-0044 branch):

- `lir.oxl` — 26 op kinds (`k_dbg..k_copy`): imm/fimm/mov/bin/fbin/
  cmp/un/ld/st/lea/leag/call/calli/callv/ret/bra/brc/deferp/deferr/
  frame/clos/reload/spill/swt/copy. Scalar widths w8/w16/w32/w64/wf64;
  aggregates are slot-resident (width 0). `LirProg` = rodata strings +
  []LirFn; `LirFn` = []LirBlock with succ/pred edges.
- `regalloc.oxl` — maps vregs onto symbolic `pN` registers, prints
  `alloc <fn>: frame=N nspill=N iters=N`; frame layout decided there.
- `native.oxl` — `verify_lir` invariant oracle (block ids, edge
  symmetry, reachability), `emit_lir`/`emit_lir_alloc` text dumps.
- `lower.oxl` (2515 lines) — CkRes -> LIR lowering; the encoder never
  sees checked IR, only `LirProg` + `Alloc`.

The encoder contract is therefore: consume `(LirProg, Alloc)` and emit
machine code; pN bindings must map onto SysV AMD64 registers (arg regs
first per ABI), spills onto the frame slots regalloc reserved.

## Driver seam

`cmd/oxl/main.oxl`: `emit_and_cc` (line ~655) is the shape to mirror —
`mk_scratch_dir`, stage intermediates in a private dir, feature scans
on emitted text pick `-DOXL_*`/`-l*` flags, `exec.cmd` runs the tool,
`.c` kept on failure. `emit_and_llvm` (~line 895) is the closer
template: `--emit-llvm` keeps the IR beside `-o`, `--triple` selects
the ABI spelling, `--emit-only` skips the link.

Phase 2 adds `emit_and_native`: LIR -> alloc -> encode -> write `.o` ->
link. `--emit-obj` keeps the object; `--emit-only` stops before link
(spec). `--target native` selects the lane (non-default).

## ELF64 relocatable — writer surface

Sections needed: `.text` (code), `.rodata`/`.rodata.str*` (LirProg
rodata strings), `.data` if lowered, `.rela.text` (call/leag fixups),
`.symtab`+`.strtab` (fn globals + `rt_*` externs), `.shstrtab`.
ELF header (64-bit, ET_REL, EM_X86_64), section headers, standard
alignment. Relocation types: `R_X86_64_PC32` for call rel32,
`R_X86_64_PC32`/`32S` for leag rodata refs, `R_X86_64_64` for any
absolute slots. Encoding must be byte-deterministic (ADR-0027 fork 7
extends the fixpoint to `.o` bytes) — all hash/iteration order must be
sorted or index-ordered.

## x86_64 encoder — the hard part

Variable-length: REX prefix (W/R/X/B), ModRM + SIB addressing,
imm8/32/64. Minimum instruction set covers the 26 LIR ops: mov
reg/reg, reg/imm, [mem] ops, lea, add/sub/imul/cmp and logical bins,
setcc/jcc for cmp+brc, jmp rel32, call rel32/indirect, ret, push/pop
for prologue/frame, syscall-free (rt_* calls carry I/O). f64 ops are
scalar SSE2 (movsd/addsd/.../ucomisd) — wf64 width already in LIR.

## SysV AMD64 ABI edge

- arg regs: rdi/rsi/rdx/rcx/r8/r9 (int), xmm0-7 (f64); ret rax/xmm0
- callee-saved: rbx/rbp/r12-r15; caller-saved the rest
- stack: 16-byte alignment at call sites; 128-byte red zone usable
  for leaf frames
- pN -> physical mapping + spill policy lives between regalloc output
  and encoder — must be defined so `nspill`/`frame` accounting stays
  truthful in the dump.

## Link path — real fork discovered

ADR-0027 fork 5 says host linker `ld`/`ld64`. Host probe:

- `ld` at /usr/sbin/ld — present
- crt objects (crt1/crti/crtn) are NOT at the Debian path
  `/usr/lib/x86_64-linux-gnu/`; `gcc -print-file-name=crt1.o` resolves
  under the gcc install tree. On a stock cc-free box crt1.o is likely
  absent entirely (it ships with glibc-devel, which rides gcc).
- dynamic linker `/lib64/ld-linux-x86-64.so.2` present.

Tension: raw `ld` linking needs crt paths (or a self-emitted `_start`
+ libc-init story) — both tie the "zero-cc" claim to toolchain
remnants. Options for brainstorm: (a) `cc` as link-driver only in
phase 2 (never compiles — but still a cc install requirement),
(b) raw `ld` + probed crt paths + documented glibc-devel requirement,
(c) emit own `_start` (largest scope; TLS/errno init risk).
Acceptance criteria's "clean-machine install builds hello-world with
no cc" (phase 5) ultimately forces (b) or (c) + bundled lld — phase 2
should pick the smallest option that keeps CI honest.

## Runtime archive (ADR-0028)

`liboxlrt.a` built by `scripts/stage0.sh` alongside the snapshot;
driver links emitted `.o` + archive + conditional system libs (same
scan needles as emit_and_cc). Absent archive -> explicit error naming
`scripts/stage0.sh`, never a silent cc fallback.

## Acceptance (milestone spec phase 2)

- full `tests/run.sh` corpus green under `--target native` linux-x64
- differential oracle vs `--emit c`: outputs+exit codes byte-match
- byte-identical `.o` across two build hosts
- `--target native`, `--emit-obj`, `--emit-only`, `--triple` land

## Risks

- Encoder bug density (REX/ModRM/SIB) — highest per ADR-0027
- susp/frame ops (k_deferp/k_deferr/k_frame/k_clos) lower to the
  RtPoll executor protocol — largest single lowering surface; ADR-0027
  fork 6 permits a C-lane fallback diagnostic if too deep
- crt/link path decision gates the "no cc" claim
- `lld` cross-link on the linux CI host may be needed anyway if raw
  `ld` crt probing proves too distro-variant

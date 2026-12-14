# WI-0045 brainstorm — x86_64 + ELF end-to-end

Inputs: discovery.md (LIR surface, ELF writer scope, SysV edge, crt
finding), ADR-0027/0028 (direction + runtime archive), milestone spec
phase-2 acceptance. Dispositions decided per delegated authority
("pick what you recommend for best performance at build, dev and
runtime while supporting all platforms") — no new input gate.

## Divergent question: link path on Linux

Discovery found `ld` present but crt objects resolve only via the gcc
install tree — on a true cc-free host they're absent with glibc-devel.
Three options:

- **A. Raw `ld` + layered crt discovery** — probe `cc|gcc
  -print-file-name` first (free exact paths wherever a toolchain
  exists), then well-known dirs (`/usr/lib`, `/usr/lib64`,
  `/usr/lib/<triple>`, `/lib64`), `LANG_CRT_DIR` override, hard error
  listing searched paths. Honors ADR-0027's `ld` literally; phase-2
  acceptance (CI/dev hosts) always has crt; cc-free is a phase-5
  concern where bundled lld + shipped crt or a `_start` story lands.
- **B. `cc` as link-driver only** — never compiles, but keeps a cc
  install requirement the ADR explicitly moved away from; silently
  rescopes fork 5. Rejected.
- **C. Emit own `_start`, skip crt** — removes glibc-devel too, but
  replicating `__libc_start_main` init (TLS, errno, stdio, auxv) is a
  large correctness surface for zero phase-2 payoff. Rejected for
  this phase; remains the long-term escape if bundled lld ships crt.

**DECIDED: A.** Smallest scope that honors the ADR; the probe order
keeps CI identical to today while making the cc-free gap explicit as
a diagnostic, not a silent fallback.

## Convergent decisions

1. **Encoder: direct per-op switch emit, no tables.** The LIR's 26
   ops map to a small x86-64 subset (mov/movzx/lea, add/sub/imul/and/
   or/xor/cmp, setcc/jcc/jmp rel32, call rel32+indirect, push/pop/ret,
   SSE2 movsd/addsd/subsd/mulsd/divsd/ucomisd for wf64). A switch per
   op kind is the fastest emit path and the easiest to audit; the
   opt-tier seam (ADR-0027 fork 2) is a post-encode peephole hook.
2. **pN -> SysV mapping: caller-saved first, callee-saved on
   overflow.** Physical order rax, rcx, rdx, rsi, rdi, r8-r11, then
   rbx, r12-r15 (prologue save/restore only when bound). xmm0-15 for
   wf64. Calls clobber caller-saved pN — regalloc output already
   orders intervals; the encoder asserts bindings never hand a live
   range across its own clobber (verify_lir extension).
3. **Relocations: PC32 calls + rodata refs only.** All `rt_*` calls
   and `.Lstr*` refs go through `.rela.text`; no absolute addressing
   in phase 2 (non-PIE link = R_X86_64_32S leag acceptable; keep
   PC32 for uniformity).
4. **Susp ops: plan full lowering, phase-gate per ADR-0027 fork 6.**
   k_deferp/k_deferr/k_frame/k_clos lower to the RtPoll executor
   protocol. If the frame contract can't verify in-phase, the lane
   emits a "susp not yet supported by --target native" diagnostic and
   the corpus gate carves susp-tagged programs — a spec amendment to
   record, not a silent pass.
5. **Runtime archive per ADR-0028**: `scripts/stage0.sh` builds
   `target/liboxlrt.a` (cc at toolchain-build time is in-contract);
   link = `ld crt* out.o liboxlrt.a <cond-libs> -dynamic-linker
   /lib64/ld-linux-x86-64.so.2`. Absent archive -> explicit error.
6. **Differential harness**: new run.sh lane slug runs corpus
   programs through both lanes, compares stdout+exit code byte-exact;
   plus a `.o` double-emit `cmp` (determinism) and a second-host
   determinism check via the LLVM-style artifact compare CI already
   knows (extend, don't invent).
7. **Order inside the phase**: ELF writer first (deterministic, unit-
   testable on hand-built bytes), then encoder bottom-up (imm/mov/ret
   -> hello), then brc/call graph, then susp, then driver wiring +
   corpus. Keeps every landed commit testable.

## Acceptance translation (unchanged from milestone spec)

Suite green under `--target native` linux-x64 (with the fork-6 carve
only if susp slips — then the spec is amended and flagged in the PR);
differential vs `--emit c` clean; byte-identical `.o` across hosts;
`--target native`/`--emit-obj`/`--emit-only`/`--triple` land.

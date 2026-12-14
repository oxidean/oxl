# ADR-0030: Phase-2 x86_64 ELF emit — per-op switch encoder, caller-saved-first pN map, raw `ld` + layered crt discovery

Status: accepted (WI-0045) — 2026-12-11

## Decision

Phase 2 (x86_64 + ELF end-to-end, milestone spec P2) lands the emit
half of the native lane with three bindings:

**Encoder.** A direct per-op switch emitter in
`bootstrap/codegen/native/x86/` — each of the 26 LIR op kinds maps
to a fixed x86-64 instruction sequence (mov/movzx/lea, ALU bins,
setcc/jcc/jmp rel32, call rel32+indirect, push/pop/ret, SSE2 for
wf64). No match tables: the LIR is already an op enum, so a switch
is the fastest emit path and the most auditable. The ADR-0027
opt-tier seam survives as a post-encode peephole hook over emitted
bytes, not a second encoding layer.

**Register binding.** `pN` maps into SysV AMD64 in caller-saved-first
order (rax, rcx, rdx, rsi, rdi, r8–r11), then callee-saved
(rbx, r12–r15) with prologue save/restore emitted only for bound
regs; xmm0–15 serve wf64. Because calls clobber the caller-saved
prefix, `verify_lir` gains an assertion that no live range is bound
across a clobber it can't survive — the phase-1 oracle becomes the
ABI-contract checker.

**Link.** `ld` invoked directly — never `cc`, per ADR-0027 fork 5.
crt objects resolve by layered probe: `cc|gcc -print-file-name`
when a toolchain exists, then well-known dirs (`/usr/lib`,
`/usr/lib64`, `/usr/lib/<triple>`, `/lib64`), then `LANG_CRT_DIR`;
absent crt yields a diagnostic naming searched paths — never a
silent cc fallback. Relocations stay PC32-only (calls + leag
rodata refs); `.o` output is byte-deterministic so the ADR-0006
fixpoint extends to object bytes.

## Forks resolved

1. **Raw `ld`, not `cc`-as-link-driver** — `cc` in link mode never
   compiles, but it silently preserves the toolchain install gate
   ADR-0027 removed. The discovery finding (crt objects ship with
   glibc-devel, absent on cc-free hosts) is accepted as a phase-2
   diagnostic surface: CI/dev hosts always carry crt; the phase-5
   clean-machine target is where bundled lld + a shipped-crt or
   `_start` story resolves it for real.
2. **Susp ops planned, phase-gated** — k_deferp/k_deferr/k_frame/
   k_clos lower onto the RtPoll executor protocol per ADR-0027
   fork 6. If the frame contract can't verify inside this WI, the
   lane answers susp programs with a "not yet supported by
   --target native" diagnostic and the corpus gate carves
   susp-tagged programs — recorded as a spec amendment, not a
   silent skip.
3. **ELF writer before encoder** — the format is fixed and unit-
   testable on hand-built bytes; landing it first keeps every
   later commit's `.o` inspectable with `readelf`, and the
   two-host determinism gate exercises a stable artifact.

## Consequences

- `scripts/stage0.sh` gains a `liboxlrt.a` build (rt.c -> objects ->
  `ar`); the driver errors toward it when absent (ADR-0028).
- The link probe makes `gcc`/`cc` a *build-time convenience*, not a
  dependency: when present it answers `-print-file-name`; when absent
  the dir scan or `LANG_CRT_DIR` must suffice.
- A susp carve, if triggered, weakens phase-2 acceptance — the spec
  amendment + corpus tagging must land in the same PR, and the
  remaining susp work re-files as its own WI.

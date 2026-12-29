# WI-0047 discovery — native backend phase 4: COFF/PE + Win64 + lld

## Scope (from WI-0043 milestone spec, phases §4)

- COFF/PE object writer (`bootstrap/codegen/native/coff.oxl`)
- Win64 shadow-space ABI + Windows-ARM64
- **Bundled `lld`/`lld-link` required** — the only phase needing a
  bundled linker (milestone spec: "no lld on any host; host linkers
  only for same-OS targets" is the ELF/Mach-O posture; Windows
  phase requires bundling — documented dependency)
- Acceptance: native lane green on windows-x64 runner;
  windows-arm64 archive produced by cross-link + artifact-verified

## Dependency

Gated on WI-0046 (phase 3: AArch64 + Mach-O/ELF) — the
LIR→ISA→OS-writer layering and per-target runtime archive
machinery land there first. Spec/brainstorm can proceed in
parallel; implementation should not start until ph3's encoder +
writer patterns are proven.

## Relevant decisions

- ADR-0034 (aarch64 axis split) — per-ISA encoder + OS writer
  layering precedent
- ADR-0030 (x86-64 ELF encode/link) — encoder/writer split
- ADR-0031 (susp fallback verifier role), ADR-0032/0033 (susp
  frames, carve scope) — susp inheritance contract ph4 must honor
- ADR-0036 — perf methodology if benchmarks needed
- `context/references/native-backend-recon.md` — existing recon

## Existing surface

- `bootstrap/codegen/native/` — x86 encoder + ELF writer (ph1-2)
- `scripts/stage0.sh` — per-target `liboxlrt.a` archive (ph3 adds
  target param; ph4 needs windows archives)
- `.github/workflows/ci.yml` — windows-latest leg exists; native
  lane currently x86_64+ELF only (main.oxl:398-427 hardcodes,
  refuses non-x86_64/non-linux --triples loudly per WI-0046 spec)

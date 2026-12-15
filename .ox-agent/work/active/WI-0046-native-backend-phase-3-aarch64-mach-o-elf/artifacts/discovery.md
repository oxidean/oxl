# WI-0046 discovery — phase 3: AArch64 + Mach-O/ELF

Parent: WI-0043 plan P3 — "AArch64 encoder, Mach-O writer,
Apple-ARM64 + AAPCS64 edges, ad-hoc codesign handling. Gate:
native lane green on macos-arm64 runner; cross-ISA parity
fixtures." Spec-of-record: WI-0043 `spec.md` + ADR-0027/0029/0030.

## What WI-0045 left (the seam the phase plugs into)

- **Driver dispatch is single-ISA.** `cmd/oxl/main.oxl:398-427`:
  `--target native` calls `native.lower` → `x86.x86_regfile()` →
  `x86.encode_prog` unconditionally; `--triple` is gated to
  x86_64-linux spellings and loudly refuses darwin/arm64. This is
  the selection point for ISA+OS.
- **RegFile is parameterized** — `native.RegSpec{id,name,cls,w,
  callee}` drives regalloc; `x86/reg.oxl` supplies the SysV table
  (caller-saved rax/rcx/rdx/rsi/rdi/r8-r11, callee-saved
  rbx/r12-r15; xmm0-15 fp, xmm15 reserved scratch). `verify_lir`'s
  clobber assertion already reads the RegFile's caller-saved
  prefix (ADR-0031) — an AArch64 RegSpec table inherits the check
  unchanged.
- **Encoder is per-ISA by design** — `x86/enc.oxl` is a per-op
  switch over post-alloc LIR emitting bytes+Relocs. Its header
  documents the x86 idiom set (r10/r11/xmm15 scratch regs kept out
  of the RegFile, 2-operand destructive ops, div/shift/copy
  plumbing). AArch64 is a *sibling encoder* (`native/arm64/` or
  `arm64.oxl` per WI-0043 layout), not a port of these idioms:
  AArch64 is fixed-width 3-operand non-destructive — different
  lowering of the same LIR ops, shared `locs[]` vreg→preg contract.
- **ELF writer is x86-bound but small** — `elf.oxl` (408 lines)
  hardcodes `EM_X86_64` (line 256) and `R_X86_64_*` relocs
  (PC32/PLT32/32S/64 at lines 46-58). linux-aarch64 reuses the
  writer with `EM_AARCH64` + `R_AARCH64_*`; Mach-O is a new writer
  (`macho.oxl`, ~similar size class).
- **ObjImage/`diags` channel is OS-agnostic** — `encode_prog`
  returns `ObjImage` with `.text`, rodata, relocs, diags; writers
  consume it. Reloc `typ` field today carries R_X86_64_* codes —
  the enum needs OS/ISA-wide codes or per-writer interpretation.
- **Link stage is ELF-linux shaped** — `link.oxl` `crt_probe()`
  scans `cc/gcc -print-file-name` for crt dirs, `link_obj()`
  invokes `ld`. Darwin needs `ld64`/`lld` with `crt1.o` from the
  SDK (xcrun/SDKROOT probe), `-lSystem` instead of crt0/libc paths,
  and arm64 outputs need linker-applied ad-hoc `codesign`
  (ld64/lld apply `-` signing automatically for arm64 — verify,
  don't assume).
- **Runtime archive**: `scripts/stage0.sh rt` builds
  `target/liboxlrt.a` from rt.c — per-target archives needed for
  darwin-arm64 (and linux-aarch64 for cross-link CI evidence).

## What the phase must build

- **`native/arm64/enc.oxl`** — AArch64 encoder over the same LIR:
  fixed-width insns, x0-x18/x19-x28 GPR partitioning, v0-v31 FP,
  SP/FP/LR conventions (stp/ldp frame records, x29/x30 pair),
  scratch-reserved regs (x16/x17 are the linker-veneer regs —
  reserved, mirroring the r10/r11 pattern), conditional branches,
  ADRP+ADD for symbol addressing (Mach-O/ELF both need it).
- **AAPCS64 ABI edge** — arg marshalling tables paralleling the
  SysV ones in x_call/x_callv (x0-x7 + stack gp, v0-v7 fp, x8 sret
  pointer, 16-byte sp alignment at call sites — shared invariant).
- **`native/macho.oxl`** — Mach-O writer: MH_MAGIC_64,
  LC_SEGMENT_64 sections (`__text`,`__cstring`/rodata), nlist
  symtab, `ARM64_RELOC_*` reloc entries (BRANCH26, PAGE21,
  PAGEOFF12, UNSIGNED), deterministic emission per ADR-0006.
- **darwin link path** — `ld64`/`lld` discovery (`LANG_LD`
  override exists), SDK crt probe, `-lSystem` + platform min-version
  handling, codesign validation in tests.
- **CI** — native lane leg on `macos-*` (arm64) runner executing
  the same run.sh corpus; linux-x64 leg gains aarch64 cross-emit
  determinism (byte-identical objects across hosts) since no
  linux-aarch64 runner exists — evidence is object bytes + archive
  contents, documented per WI-0043 spec.

## Open questions for brainstorm/spec

- `suspend`/`fork-6` interactions: WI-0049 lands susp on x86 first;
  does P3 encode susp ops for arm64 too, or does the carve list
  stay ISA-split? (WI-0049's ADR-0032 staging is x86-scoped —
  arm64 carve inheritance is a spec decision.)
- Triple grammar: `--triple aarch64-apple-darwin` /
  `aarch64-linux-gnu` accepted spellings + a `--triple native`
  host-default rule (host arch via `rt_host_arch()` extern already
  exists at main.oxl:35).
- Whether `native.lower`'s LIR stays fully ISA-agnostic (yes by
  design — confirm no x86-isms leaked, e.g. w8/w64 width enums map
  to AArch64 32/64-bit operand forms).
- Mach-O symtab ordering rules for determinism (sorted symbols,
  no timestamps — same ADR-0006 rule as ELF).

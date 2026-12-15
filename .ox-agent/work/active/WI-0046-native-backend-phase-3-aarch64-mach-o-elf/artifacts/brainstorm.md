# WI-0046 brainstorm — AArch64 + Mach-O/ELF (phase 3)

Discovery: `artifacts/discovery.md`. Bound by: WI-0043 spec P3,
ADR-0027/29/30/31/33. Constraint: strictly sequential after
WI-0045's machinery — this phase is where "per-ISA" and "per-OS"
become real axes, so every fork here sets a precedent WI-0047
(COFF/Windows) inherits.

## Fork 1 — intra-phase sequencing

- **A. linux-aarch64 first, then darwin-arm64.** The ELF writer,
  link path, and run.sh gate already exist; the arm64 encoder is
  the only new component for `aarch64-linux-gnu`. Its correctness
  evidence is object determinism (no aarch64 runner) + the
  byte-identical-cross-host gate — then darwin-arm64 adds the
  Mach-O writer + ld64 + real-run coverage on the macos CI leg.
  **Recommended**: the encoder gets its first gate against an
  existing writer instead of landing beside a new one.
- **B. darwin-arm64 first** — pairs a new encoder with a new
  writer; a byte-level bug bisects worse. Rejected.
- **C. Both at once** — no intermediate gate. Rejected.

## Fork 2 — reloc type space

`native.Reloc.typ` carries `R_X86_64_*` codes today; ELF validates
and writes them. AArch64 needs `R_AARCH64_*` (ELF) and
`ARM64_RELOC_*` (Mach-O) codes.

- **A. One shared int space, writer-scoped meaning** — `typ` is
  "the code the writer emits"; the arm64 encoder emits its own
  codes and the ELF writer validates them against the selected
  e_machine. Smallest change. **Recommended.**
- **B. Lane-agnostic reloc kind enum** (`k_reloc_pc32`,
  `k_reloc_abs64`, …) mapped per writer — cleaner long-term but
  reloc semantics don't map 1:1 (Mach-O needs paired
  PAGE21+PAGEOFF12); an abstract enum hides that. Defer until a
  third writer forces it (WI-0047 decision, not this one's).

## Fork 3 — Mach-O paired relocs

ARM64 symbol refs commonly need a reloc *pair* (PAGE21 +
PAGEOFF12) at one site — the Reloc record (single typ+offset)
expresses pairs only as two entries with an implicit ordering
contract.

- **A. Two Reloc entries, adjacency contract** — encoder emits
  them consecutively; writer asserts the pairing.
  **Recommended**: no record-shape change; ELF single-reloc
  sites unaffected.
- **B. Compound reloc record** (aux slot for the pair partner) —
  churns the ObjImage schema for one writer. Rejected.

## Fork 4 — AAPCS64 ABI edge

- **A. Parallel marshalling table in the arm64 encoder** — its
  own arg/classification tables (x0-x7 gp, v0-v7 fp, stack
  overflow, x8 sret, 16-byte sp align) next to `x_call`-shaped
  dispatch. **Recommended** — mirrors how x86 does it; the shared
  invariant (sp alignment) stays asserted by `verify_lir`'s
  parameterized clobber check (ADR-0031).
- **B. Factor an ABI-grammar module** — premature: two data
  points (SysV, AAPCS64) don't yet pin the abstraction; WI-0047's
  Win64 will be the third data point to factor on. Rejected for
  now, flagged for WI-0047.

## Fork 5 — darwin link path

- **A. `ld64`/`ld` host linker + SDK probe** — mirror of
  `crt_probe()`: `xcrun --show-sdk-path` (or `SDKROOT`) for
  crt/dyld edges, `-lSystem`, `-platform_version`; ad-hoc codesign
  is applied by the linker itself for arm64 targets (verify on
  the runner — if not, explicit `codesign -s -` post-step).
  **Recommended** — spec says host linker for Mach-O phase;
  `LANG_LD` override already exists.
- **B. lld bundled early** — pulls WI-0047's lld machinery
  forward; rejected (phase boundary is deliberate).

## Fork 6 — susp surface inheritance (ADR-0033)

WI-0049 may or may not have landed when this phase starts.

- **A. Inherit-and-encode** — arm64 encodes whatever susp ops the
  x86 lane already handles; anything unencoded carves per-ISA
  with the same loud-diag contract. **Recommended** — consistent
  with ADR-0033; carve tags name the ISA implicitly via the lane.
- **B. Freeze carve at WI-0045 surface for arm64** — would carve
  defer/clos on arm64 even after x86 supports them: dishonest
  asymmetry. Rejected.

## Carry-overs / disagreements

- **linux-aarch64 run evidence is determinism + archive checks,
  not execution** — stated plainly per WI-0043 spec; if a
  userspace-qemu CI lane ever lands, the gate upgrades without
  spec churn.
- **`--triple` grammar** needs the spec's pick: accept
  `aarch64-linux-gnu`, `arm64-apple-darwin`/`aarch64-apple-darwin`,
  plus host-default; reject other spellings loudly (mirrors the
  existing phase-2 refusal shape).
- **x16/x17 reserved**: AArch64's linker-veneer regs play the
  r10/r11 scratch role but MUST NOT be used across calls — the
  RegFile excludes them; the encoder uses x9-x15 for scratch
  instead (documented in spec).
- **Mach-O determinism**: nlist ordering + no timestamps (same
  ADR-0006 rule); `-no_uuid` or deterministic UUID handling needed
  on the link path — verify, don't assume.

## Decision-ready summary

Recommended package: linux-aarch64-then-darwin-arm64 staging;
writer-scoped reloc codes; paired relocs via adjacency; per-ISA
ABI table beside x_call-style dispatch; host `ld64` + SDK probe
link path; susp inheritance per ADR-0033.

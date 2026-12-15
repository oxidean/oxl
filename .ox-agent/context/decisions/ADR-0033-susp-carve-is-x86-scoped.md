# ADR-0033: the susp carve list stays x86_64-scoped; WI-0046/47 inherit the susp surface at their start

Status: accepted (WI-0049) — 2026-12-15

## Decision

`tests/native_carve.txt` and the fork-6 carve itself are defined
per-ISA. WI-0049 closes the carve for **x86_64+ELF only**; when
WI-0046 (AArch64) and WI-0047 (COFF/Windows) add their encoders,
each inherits the susp surface that exists at that moment — the
same LIR ops, lowered identically — and must encode it or keep a
per-ISA carve entry for whatever is not yet encodable.

## Consequences

- WI-0049's acceptance ("carve list → empty or enumerated
  residue") is measured on x86_64 only; no arm64 gate is implied.
- New-encoder phases cannot silently widen the hole: a susp op
  unsupported on AArch64 gets its own carve tag in that lane's
  diagnostics, exactly as the x86 lane did in WI-0045.
- `verify_lir`'s ABI-parameterized checks (ADR-0031) already key
  on the RegFile's caller-saved prefix, so susp lowering stays
  ISA-agnostic by construction — only encoders differ.

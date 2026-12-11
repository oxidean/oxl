# WI-0043 discovery — custom compiler backend (#335)

Recon written to `context/references/native-backend-recon.md` (indexed).

## Headline findings

1. The emit seam (`CkRes -> str -> external tool`) is uniform across
   the C/JS/LLVM lanes and well-isolated: `target_lane()` +
   `compile_res()` + `emit_and_<lane>()` in `cmd/oxl/main.oxl` are
   the three touch points for a new lane.
2. A native object lane breaks that seam in exactly two places:
   binary (not text) output, and linker-only (not compiler)
   invocation. `runtime/rt.c` compiled-per-build becomes a
   precompiled `liboxlrt` shipped in release archives.
3. ADR-0013's forks are binding precedent: no link-time external
   deps (favors in-oxl emitters over libLLVM — already satisfied),
   susp fns must keep the frame+poll lowering contract with rt.c's
   executor, deterministic emit for the fixpoint gate.
4. The issue's open questions map to real forks: primary dev target
   (recommend linux-x86_64 ELF — host OS of CI + dev machines, SysV
   is the best-documented ABI), debug info (defer — not needed for
   correctness), linker strategy (host linker first, lld bundle as
   follow-up), extra package managers (defer — Phase 5 concern).
5. Scale: this is milestone work (5 phases × deep OS/ISA surface).
   Recommend milestone decomposition over one mega-WI.

## Specs of record consulted

- ADR-0013 llvm-backend-emit-lane (emit seam + susp contract)
- ADR-0005 driver-monolith, ADR-0006 seed-and-fixpoint
- ADR-0001/0002 release shape, ADR-0023 test budgets
- context/references/toolchain-driver-inventory.md

No drift: the issue extends the documented codegen seam rather than
contradicting any spec of record.

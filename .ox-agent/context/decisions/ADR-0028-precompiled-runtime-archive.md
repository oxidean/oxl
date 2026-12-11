# ADR-0028: Native lane links a precompiled runtime archive — per-target `liboxlrt.a`/`oxlrt.lib` replaces per-build `rt.c` compilation

Status: accepted (WI-0043) — 2026-12-11

## Decision

The native emit lane (ADR-0027) does not compile `runtime/rt.c`
beside each build. The driver links emitted objects against a
precompiled runtime archive shipped per target —
`liboxlrt.a` (ELF/Mach-O) or `oxlrt.lib` (COFF) — plus the same
conditional system libs the C lane scans for (sqlite/net/math/
crypto).

Forks resolved:

1. **Archive over per-build rt.c** — the native lane's whole
   point is removing the compiler from the user's machine;
   compiling rt.c per build would keep a `cc` dependency alive
   inside the "zero-cc" lane. The runtime is compiled once per
   target, by the toolchain's own release machinery (and by
   `scripts/stage0.sh` for dev builds — the same place the C
   snapshot is regenerated).
2. **Freshness rides the snapshot gate** — `liboxlrt.a` is built
   from the same `rt.c`/`rt.h` checkout the stage-0 snapshot
   covers; a stale archive fails the adjacent fixpoint/
   determinism checks rather than drifting silently. The
   archive is a build artifact, not a checked-in blob: source
   truth stays `runtime/rt.c`.
3. **Archive contents are the runtime only** — `rt_*.o` objects
   packaged per target triple; `rt.h` ships beside it for
   extern-boundary reference. No conditional libs inside the
   archive: sqlite/net/crypto remain system libs resolved at
   link time exactly as the C lane resolves them — the emitted
   reference scan decides which to link, unchanged.
4. **Release archives embed the archive** — the 6-target
   release matrix (issue #335 Phase 5) produces one
   `liboxlrt.a`/`oxlrt.lib` per target triple inside each
   bundle, beside `oxl` + `rt.h` + `LICENSE`. Users of a
   released archive never build the runtime.
5. **C lane is untouched** — `emit_and_cc` keeps compiling
   `rt.c` per build. The archive is the native lane's link
   contract only; the fallback/reference lane's behavior does
   not change.

## Consequences

- A new artifact type enters the build graph: per-target
  runtime archives, produced by stage0 locally and the release
  matrix in CI — the release pipeline's first compiled (non-
  text) deliverable.
- `rt.c` changes now affect two cache surfaces (stage0 snapshot
  + runtime archive); both are rebuilt by `scripts/stage0.sh`
  and both are covered by the determinism gates.
- Local native-lane builds require the archive to exist —
  absent it, the driver errors with a pointer to
  `scripts/stage0.sh` rather than falling back to cc silently.
- The Windows phase's bundled `lld`/`lld-link` resolves both
  `oxlrt.lib` and system import libs — the archive contract
  does not depend on MSVC/LINK.EXE conventions.

# WI-0053 — Discovery: compile-time performance, go-class builds

## Goal

`oxl build` on a real project should feel like `go build` — sub-second dev
cycles, no `cc` dependency on the hot path.

## Measured anchors (2026-12-15, hello-scale fib.oxl)

| lane | build time |
|---|---|
| `oxl build` (C lane, emits C → `cc -O2` → link) | ~920ms |
| `oxl build --target native` (emit → ELF direct) | **~40ms** |
| `go build` equivalent | ~260ms |

The structural win is already built: the native lane is ~23× faster than the
C lane and ~6.5× faster than `go build` on this input — it just isn't the
default and can't yet compile the full language (susp carve, WI-0049).

## Work streams

1. **Flip the dev default** — `--target native` for `oxl build`/`run`/`test`
   once WI-0049 P9.3 retires the susp carve list. C lane stays for release
   builds and the parity gate. Flag: `oxl build --target c` escapes back.
   Prereq detail: native link currently drives `cc` for crt objects —
   WI-0047's bundled-ld/probe work removes that; acceptable interim.
2. **Measure a real project** — hello-scale lies; time `oxl build` on a
   multi-package std-importing project vs `go build` equivalent. Find where
   emit time actually goes (check → emit → link split; `x86drv` exists for
   isolation).
3. **Secondary levers** (only if measurement demands): cached stdlib object
   archives (per-std-package `.o` + manifest hash), parallel unit codegen,
   skip re-link when inputs unchanged.
4. **Self-build path**: stage0 emit+build is the CI-critical build —
   keep fixpoint gate intact while trimming its wall time.

## Acceptance

- `oxl build` hello-scale ≤ ~100ms cold (already ~40ms measured).
- Medium multi-package project: within ~1.5× of `go build` for equivalent
  source size — go is the bar, not the ceiling.
- `oxl run`/`oxl test` inherit the fast lane; carve-listed sources fall back
  to C lane with a loud diagnostic, not a silent target switch.
- docs: build/test/run pages updated for the new default target semantics.

## Dependencies

- Needs: WI-0049 (P9.3 retires the carve — can't default a lane that rejects
  susp code), WI-0047 (cleaner link path), WI-0046 for arm64 dev machines.
- Informs/is informed by WI-0051's build-time measurements.

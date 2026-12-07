# WI-0034 plan — susp-declared `http.Handler.route` (issue #299)

Spec: `artifacts/spec.md` · Direction: ADR-0020 Option A.

## Stage 1 — std decl + doc comment (done on branch)

- `std/net/http/http.oxl`: `interface Handler { susp route(method: str,
  path: str, body: str) -> Resp }`; doc comment records susp contract +
  ready-shim for sync impls; module-doc snippet updated to match.
- Gate: `oxl fmt` on the file is a no-op; issue's repro shape compiles.

## Stage 2 — semantics doc

- `docs/semantics/methods.md` §Limits: replace the stale
  "vtable-reachable methods may not suspend" bullet with the `susp`
  marker contract — syntax, RtSuspDesc dispatch, satisfaction matrix,
  spawn/goin gate, spawnBlocking-of-susp-fn as the serve shape.

## Stage 3 — end-to-end test

- `tests/http_susp_handler.oxl` (new): susp `App.route` impl serves
  (a) a bare `net.dial_timeout` upstream dial and (b) a full `http.get`
  proxy call through `http.serve` — the issue's two shapes. Assertions
  on status + body; second round-trip proves the accept loop survives
  parked tasks. Runs under `oxl run` (`exit(0)` ends the accept loop),
  marker `susp handler done`.
- `tests/run.sh`: build + run the binary after the httpclient block,
  `with_timeout 30`.

## Stage 4 — verification gates

- `bash tests/run.sh ./target/oxl` green — covers: httpclient tests
  (sync impl → ready-shim on susp Handler), `tests/diag/` parity
  (iface_susp_nonsusp/method_susp still reject susp impl vs non-susp
  iface), `tests/iface_susp*` matrix, susp-marker parse probes.
- `scripts/stage0.sh emit` — regenerate `bootstrap/stage0/oxl.c` in the
  same PR (std changed; driver doesn't import std/net/http so a null
  diff is plausible — emit is run regardless per repo policy).

## Dependencies / risks

- `route_serve` becoming susp is *required*, not a risk: the
  susp-callee spawn emit (`rt_spawnb_task`) is exercised by existing
  susp spawn tests; the per-conn try-scope still contains handler
  traps.
- No std sibling interfaces need the marker (audit in spec §2).
- CI: commit subjects SemVer-prefixed conventional, no AI attribution;
  PR body carries `Fixes #299`.

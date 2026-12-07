# WI-0034 implementation log — susp `http.Handler.route` (issue #299)

## Red → green evidence

**RED (pre-fix, main + worktree `target/oxl`):**

- Issue's repro shape — `App.route` calling `net.dial_timeout`:
  `error [check] suspendable method 'App.route' — 'App' satisfies
  interface 'http.Handler' whose method 'route' is not declared 'susp'`
- `susp`-in-body parse check (`interface Handler { susp route(…) }`):
  compiles — parser gap already closed on main.
- `unparsed 'susp'` reproduction: `susp interface Handler {…}` and
  `susp fn (a App) route(…)` both produce exactly
  `error [parse] unparsed 'susp'` (Node.Skip → check.oxl:7504) —
  explaining the reporter's claim on an out-of-grammar position (or a
  pre-#171 build).

**Change:**

- `std/net/http/http.oxl`: `susp` marker on `Handler.route` + doc
  comment; module-doc snippet updated.
- `docs/semantics/methods.md`: §Limits rewritten for the susp-marker
  contract (stale since #171).
- `tests/http_susp_handler.oxl` (new) + `tests/run.sh` registration.

**GREEN (post-fix `target/oxl`):**

- Repro app: compiles and runs.
- `tests/http_susp_handler.oxl`: builds; run output:

  ```
  listening on :18344
  susp handler done
  ```

  Both susp shapes verified end-to-end through `serve()` — bare
  `net.dial_timeout` in `route` and a full `http.get` proxy call —
  with a second round-trip proving the accept loop stays healthy.
- `oxl fmt std/net/http/http.oxl`: exit 0, output identical
  (marker preserved).

## Satisfaction-matrix behavior (verified)

| iface | impl | expected | evidence |
|---|---|---|---|
| susp `Handler.route` | susp `App.route` | pass, descriptor dispatch | http_susp_handler run |
| susp `Handler.route` | sync impls (http-hello, http-crud-sqlite, httpclient_test/rich) | pass via ready-shim | existing suite |
| non-susp iface | susp impl | reject | tests/diag/iface_susp_nonsusp + method_susp (unchanged) |
| susp iface | `spawn`/`goin` on `w.m()` | reject | tests/diag/iface_susp_spawn + iface_susp_goin (unchanged) |

## Files touched

- `std/net/http/http.oxl`
- `docs/semantics/methods.md`
- `tests/http_susp_handler.oxl` (new)
- `tests/run.sh`
- `.ox-agent/context/references/issue-299-susp-handler-route.md`,
  `.ox-agent/context/decisions/ADR-0020-susp-http-handler-route.md`,
  WI-0034 artifacts

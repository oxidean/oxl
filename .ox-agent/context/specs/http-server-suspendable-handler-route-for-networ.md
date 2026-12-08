---
covers:
  - std/net/http/http.oxl
  - docs/semantics/methods.md
  - tests/http_susp_handler.oxl
  - tests/run.sh
---

# WI-0034 spec — susp-declared `http.Handler.route` (issue #299)

Direction: **Option A** (ADR-0020) — mark `route` susp on the existing
`interface Handler`. No parser/checker/codegen work: the WI-0020
descriptor-slot susp-vtable ABI (issue #135, #171) already implements
everything the fix needs.

## 1. Problem

`interface Handler { route(method: str, path: str, body: str) -> Resp }`
declared `route` non-suspending. Any impl that transitively suspends —
the issue's `net.dial_timeout` inside `route` — fails the D3 post-pass:

```
error [check] suspendable method `App.route` — `App` satisfies
interface `http.Handler` whose method `route` is not declared `susp` —
add `susp` to `http.Handler.route` or make `App.route` non-suspending
```

The issue also reports `error [parse] unparsed 'susp'` when adding
`susp` to the interface. **Verified on this worktree's `target/oxl`:**
the in-body marker parses on main (WI-0020 shipped it); `unparsed
'susp'` reproduces only when `susp` appears where the grammar has no
marker slot — `susp interface Handler {…}` and `susp fn (a App)
route(…)` both land on `p_item`'s `Node.Skip` path → `check` reports
`unparsed 'susp'` (parser.oxl:1408–1411, check.oxl:7504). The reporter
most likely used one of those shapes or a pre-#171 build. There is **no
parser gap to fix** — claim (a) holds.

## 2. Change surface

| file | change |
|---|---|
| `std/net/http/http.oxl` | `interface Handler { susp route(…) -> Resp }`; doc comment records the susp contract + ready-shim |
| `docs/semantics/methods.md` | §Limits bullet rewritten: `susp` marker syntax, RtSuspDesc dispatch, satisfaction matrix, spawn/goin gate (was stale since #171 — claimed vtable methods can't suspend) |
| `tests/http_susp_handler.oxl` | NEW: end-to-end susp handler through `serve()` |
| `tests/run.sh` | register the new binary + marker assert (auto-added to `rb_list` via the `$RB/` grep) |

Sibling audit: `std/net/http` is the only package with a `Handler`
contract — http2 exposes no server API, http3/grpc have no handler
iface, websocket's `transport` is an internal Conn abstraction (stays
sync). `xconn` (client.oxl) is a transport iface, not a handler. No
other decl needs the marker in this change.

## 3. Semantics

- `route` susp-declared ⇒ susp impls dispatch through the
  `RtSuspDesc` slot (`{poll, make, res_off}`); sync impls still satisfy
  via the ready-shim — **no existing code breaks**
  (http-hello, http-crud-sqlite, httpclient_test impls are sync).
- `route_serve(h: Handler, …)` calls `h.route(…)` → susp by
  *declaration* ⇒ `route_serve` is susp ⇒ `spawnBlocking route_serve`
  takes the susp-callee emit (`rt_task_new(o_poll_route_serve)` +
  `rt_spawnb_task`). The parked task holds only its own blocking-pool
  thread — per-request isolation is unchanged; the per-conn try-scope
  (`rt_scope_new`/`rt_scope_join_free`) still contains handler traps.
- Satisfaction matrix (unchanged from WI-0020):

  | iface method | impl method | result |
  |---|---|---|
  | `susp` | susp | OK — descriptor dispatch |
  | `susp` | sync | OK — ready-shim |
  | non-`susp` | sync | OK — thunk |
  | non-`susp` | susp | reject — signature mismatch |

- `spawn`/`goin` on `h.route(…)` directly stays rejected (WI-0020
  gate); the serve path never does it.

## 4. Acceptance criteria

1. `interface Handler { susp route(…) }` in std; `oxl fmt` on the file
   is a no-op (marker preserved).
2. The issue's repro compiles: `App.route` calling `net.dial_timeout`
   satisfies `http.Handler`.
3. End-to-end: `tests/http_susp_handler.oxl` — a susp `route` impl
   serving real upstream network I/O through `serve()` (bare
   `dial_timeout` dial AND a full `http.get` proxy call) returns
   correct responses; run under `oxl run` (exit(0) ends the accept
   loop) with marker `susp handler done`.
4. Satisfaction-matrix behavior unchanged: `tests/diag/iface_susp_nonsusp`
   + `method_susp` still reject susp impls against non-susp iface
   methods; `tests/iface_susp_shim` still passes a sync impl through a
   susp-declared slot; existing http tests prove the shim against
   `http.Handler` specifically.
5. `bootstrap/stage0/oxl.c` regenerated via `scripts/stage0.sh emit` in
   the same PR (std change; the snapshot embeds only the driver —
   expected no diff, emit run regardless per repo policy).
6. `bash tests/run.sh ./target/oxl` green.

## 5. Non-goals

- No parser changes (gap already closed on main).
- No new spawn modes; `spawn`/`goin` on vtable susp calls stays
  rejected.
- No other std iface flips (`tls.Verifier.check` noted as the only
  plausible follow-up — separate analysis).
- No JS-lane test additions — the new fixture runs the C lane like the
  other httpclient tests.

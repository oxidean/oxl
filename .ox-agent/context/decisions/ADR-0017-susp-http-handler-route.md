# ADR-0017: `http.Handler.route` is susp-declared

Status: accepted (WI-0034, issue #299)

## Context

The std HTTP server's handler contract,
`interface Handler { route(method: str, path: str, body: str) -> Resp }`,
declared `route` non-suspending. Any impl that performs its own network
I/O — `net.dial_timeout`, `http.get`, channel ops — is transitively susp
and failed checking: `` `App` satisfies interface `http.Handler` whose
method `route` is not declared `susp` ``. Server handlers were limited to
compute + local I/O; the BFF/proxy shape (handler → upstream call) was
inexpressible.

WI-0020 (issue #135, #171) had already shipped the machinery: `susp` as
a contextual marker in `interface {}` bodies, `RtSuspDesc` descriptor
slots in the vtable, ready-shim frames for sync impls, and susp
propagation by declaration. The std decl was simply never marked.

## Decision

Mark `route` susp on `interface Handler`:

```oxl
interface Handler { susp route(method: str, path: str, body: str) -> Resp }
```

No checker/parser/codegen changes — the ABI carries it.

## Rationale

- `serve` already dispatches `h.route` inside `route_serve`, spawned via
  `spawnBlocking` — one dedicated blocking-pool task per request. A
  suspending route parks only that thread; sibling connections and the
  accept loop are unaffected. The issue's own proposal #1.
- The satisfaction matrix keeps every existing handler legal: sync impls
  satisfy a susp-declared method through the ready-shim slot, so
  http-hello, http-crud-sqlite, and `tests/httpclient_*` compile and run
  unchanged.
- Alternatives rejected: a second `SuspHandler` interface splits the
  contract and keeps the failure mode on the wrong pick; a
  synchronous-only client mode doesn't exist and preserves the split;
  checker-side inference would contradict susp-by-declaration (the
  signature, not the impl, fixes the calling convention).

## Consequences

- `route_serve` (and any future caller of `h.route`) is susp — required,
  and already handled by the susp-callee `spawnBlocking` emit
  (`rt_spawnb_task`).
- `spawn`/`goin` on `h.route(...)` directly stays rejected per the
  WI-0020 gate — the serve path never does this.
- Other std interfaces stay non-susp by default; `tls.Verifier.check`
  (CRL/OCSP-shaped verification) is the only known plausible follow-up
  and needs its own analysis.
- `docs/semantics/methods.md` §Limits was stale since #171 (it still
  claimed vtable methods cannot suspend); corrected in the same change.

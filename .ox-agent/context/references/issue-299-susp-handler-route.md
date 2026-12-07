---
title: issue #299 recon — susp-capable http.Handler.route
covers:
  - std/net/http/**
  - bootstrap/parser/**
  - bootstrap/check/**
  - bootstrap/codegen/**
  - docs/semantics/methods.md
  - tests/**
---

# Recon: issue #299 — susp-capable `http.Handler.route`

Discovered while dispatching WI-0034. Key facts verified against
`./target/oxl` built from `bootstrap/stage0/oxl.c` at
`fix/wi0034-susp-handler-route-299`:

- The parser already accepts `susp` inside `interface {}` bodies on
  main — WI-0020 (merged as 9c61abe, issue #135) shipped the
  descriptor-slot susp-vtable ABI: `Node.Method.susp`
  (bootstrap/parser/parser.oxl:72, in-body marker at :1323–1343),
  `IMethod.susp`, susp seeding + edge propagation, and RtSuspDesc
  codegen in both C and JS lanes.
- The reporter's `error [parse] unparsed 'susp'` is reproducible on
  current main ONLY when `susp` is used in a position the grammar
  doesn't take — e.g. `susp interface Handler {…}` or `susp fn (a App)
  route(…)` both land on `p_item`'s `Node.Skip` path
  (parser.oxl:1408–1411 → check.oxl:7504). `interface Handler { susp
  route(…) }` parses fine, in both the single-line and multi-line
  shapes. The reporter's build may also predate #171.
- The remaining gap is the std decl: `interface Handler { route(…) ->
  Resp }` at `std/net/http/http.oxl` lacked the `susp` marker, so a
  handler impl that calls `net.dial_timeout` (transitively susp through
  `lookup_ipv4`, std/net/net.oxl:287) is rejected by the D3 post-pass:
  `` suspendable method `App.route` — `App` satisfies interface
  `http.Handler` whose method `route` is not declared `susp` ``.
- Dispatch path is already susp-safe: `serve` spawns
  `route_serve(h, …)` via `spawnBlocking` (http.oxl:335); codegen's
  susp-callee spawn path emits `rt_task_new(o_poll_*)` +
  `rt_spawnb_task` (codegen.oxl:3896–3914), so a susp route parks only
  its own blocking-pool thread — exactly the fix the issue proposes.
- No sibling handler interfaces exist: `std/net/http` is the only
  package with a `Handler`/`route` contract (http2 has no server API,
  http3/grpc expose no handler iface, websocket's `transport` is an
  internal Conn abstraction that stays sync).
- Satisfaction-matrix coverage already exists generically:
  `tests/iface_susp*.oxl` (positive incl. ready-shim),
  `tests/diag/iface_susp_nonsusp.oxl` + `method_susp.oxl` (susp impl vs
  non-susp iface reject), `iface_susp_spawn.oxl`/`iface_susp_goin.oxl`
  (spawn gate), and run.sh:3542–3570 susp-marker parse probes.
- `docs/semantics/methods.md` §Limits still documented the pre-WI-0020
  ban ("vtable-reachable methods may not suspend") — stale since #171.

## Related state of record

- WI-0020 archived spec:
  `work/archived/WI-0020-suspendable-vtable-calls-interface-methods-carry/artifacts/spec.md`
  — the ABI contract this change relies on (satisfaction matrix,
  RtSuspDesc layout, ready-shim, spawn/goin gate).
- ADR-0014 (selfhost-only toolchain): both diag lanes run the same
  self-hosted checker, so `tests/diag/` parity guards plumbing only.

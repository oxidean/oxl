# WI-0034 brainstorm — suspendable `http.Handler.route` (issue #299)

## Problem restated

An `http.Handler.route` impl that performs its own network I/O
(`net.dial_timeout`, `http.get`, channel ops, `sleep`) is transitively
susp and rejected by the D3 post-pass because the interface declares
`route` non-`susp`. Verified on `target/oxl` @ this worktree:

- `interface Handler { susp route(…) }` parses and builds on main —
  WI-0020/#171 already shipped the marker grammar + RtSuspDesc vtable
  ABI + checker matrix.
- `unparsed 'susp'` reproduces only when `susp` sits where the grammar
  has no marker slot (`susp interface …`, `susp fn …` → `Node.Skip` →
  check.oxl:7504). The reporter hit either that shape or a pre-#171
  build.
- The remaining gap is a one-word std decl change.

## Candidate directions

### Option A — mark `route` susp on `interface Handler` (recommended)

`interface Handler { susp route(method: str, path: str, body: str) -> Resp }`.

- The descriptor-slot ABI (WI-0020) already does everything: susp impls
  dispatch through `RtSuspDesc {poll, make, res_off}`, sync impls still
  satisfy via the ready-shim, and susp propagates to callers *by
  declaration* (`route_serve` becomes susp, `spawnBlocking route_serve`
  emits `rt_spawnb_task` — a parked frame holds only its own
  blocking-pool thread, so sibling connections are unaffected). This is
  exactly the issue's proposal #1.
- Cost: ~1 word + doc comment; zero checker/codegen changes.
- Risk: callers of `h.route` — exactly one (`route_serve`) — become
  susp, which is required for the fix anyway. Sync impls
  (http-hello, http-crud-sqlite, httpclient_test) keep compiling via
  the shim slot; verified by the existing suite.
- Satisfaction matrix already enforced and tested generically
  (`tests/iface_susp*`, `tests/diag/iface_susp_nonsusp`, spawn/goin
  gate fixtures, run.sh susp-marker probes).

### Option B — second non-susp interface + susp adapter

Keep `Handler` sync; add `interface SuspHandler { susp route(…) }` and
a `serve` overload. **Rejected:** two serve entry points for one job,
and the sync `Handler` box still can't call susp impls — the issue's
failure mode survives for anyone who picks the wrong iface. The ABI
makes the unified declaration strictly better.

### Option C — documented non-suspend handler mode

Bound handlers to a synchronous client path (issue's proposal #2).
**Rejected:** doesn't exist today (would need a blocking-only `dial`
plumbing variant through `std/net`), and it preserves the split
servicing model the issue is complaining about.

### Option D — change the checker to auto-mark any iface method when all
### impls agree

**Rejected:** susp-by-declaration is a deliberate part of the signature
(WI-0020 §3) — inference would change call conventions under callers'
feet and contradict the seeded-`ck.susp` propagation model.

## Open questions / notes

- `spawn`/`goin` on a vtable susp call stays rejected per WI-0020 —
  irrelevant here since `route_serve` is a plain-fn spawn target.
- Follow-up candidates (out of scope): `tls.Verifier.check` is the only
  other user-implementable std iface where susp plausibly matters
  (CRL/OCSP fetch); deliberately untouched — flipping it makes every
  TLS verify path susp and needs its own analysis.
- `docs/semantics/methods.md` §Limits still described the pre-#171 ban;
  updating it rides this change.

## Direction

**Option A.** One-word marker + doc updates + an end-to-end susp
handler test through `serve()`. The ABI already guarantees the rest.

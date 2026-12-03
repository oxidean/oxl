# Brainstorm — HTTP/3 over QUIC (#219 / WI-0024)

Binding inputs (IN-0009/0010/0012/0013) already resolved the largest forks:
pure-Oxl, unified PacketConn IPv4-only, aioquic peer, TLS-core prerequisite
PR + conservative caps. What remains open is *shape*: package decomposition,
TLS-core refactor form, and H3 client API surface.

## Option A — layered stdlib packages, minimal public surface

`std/net/quic` (RFC 9000/9001/9002 connection+stream+packet protection,
transport-param plumbing), `std/net/qpack` (encoder/decoder, static/literal
profile first), `std/net/http3` (H3 framing + client), with `std/net/http`
gaining an h3 selection path mirroring `http_version` selection for h2.
TLS-core refactor extracts `std/net/tls` handshake into a transport-agnostic
core consumed by both the TCP record adapter and QUIC.

- Benefits: each layer is independently reviewable and testable against RFC
  vectors; matches the spike's explicit layering; stdlib consumers see one
  coherent `http` client; packages map 1:1 to the PR decomposition.
- Costs: three new packages plus a TLS refactor is a large surface; internal
  interfaces between layers need careful contracts.
- Guard: no QUIC source lands before TLS-core and PacketConn prerequisites.

## Option B — single `std/net/http3` package, internals private

One package owns QUIC+QPACK+H3; TLS-core still refactored separately.

- Benefits: fewer public packages to stabilize; smaller API review surface.
- Costs: terrible: QUIC transport, QPACK codec, and H3 semantics have
different review audiences and vector suites; a single package forces
reviewers to hold ~5k lines of distinct-protocol code at once; harder to
land the PR series incrementally without merge-order coupling.
- Verdict: rejected — violates the separately-reviewable-PR requirement in
  spirit even if commits are split.

## Option C — QUIC under `std/net/udp`-adjacent transport package

Fold QUIC into the same package tree as the datagram transport
(`std/net/packet` or similar) so transport+QUIC review together.

- Benefits: PacketConn consumer and QUIC producer reviewed adjacently.
- Costs: PacketConn lands on a parallel branch owned elsewhere; coupling
  this WI's package layout to another workstream's naming creates
  cross-branch churn; QUIC is an L4 session protocol, not a transport
  sibling.
- Verdict: rejected — keep `std/net/quic` consuming PacketConn as a
  dependency; package boundary stays clean.

## Open sub-decisions carried into specify

1. TLS-core refactor shape: extract a `tls` package-internal core type vs a
   new sibling package. Lean: keep `std/net/tls` public API unchanged and
   expose a `Crypto`/`Handshake` seam the QUIC package consumes; the TCP
   path becomes a thin record adapter (per spike §2).
2. H3 client API: extend `std/net/http` `Client`/`Url` with an explicit
   `http3`/prior-knowledge selector vs a standalone `http3.Client`. Lean:
   mirror the h2 precedent — `http_version`-style selection with explicit
   prior-knowledge for cleartext and ALPN `h3` for TLS, plus a thin
   `http3` package for direct users.
3. QPACK profile: static table + literal-only first (IN-0009); dynamic
   table capacity deferred with an explicit error, not silent fallback.
4. Interop vectors: RFC varint/packet-protection/key-schedule/QPACK
   fixtures in `tests/` plus the aioquic peer lane; hard-fail in CI,
   skip locally when `aioquic`/`python3` absent (Node-lane precedent).

## Convergence

Select Option A. It is the only option that satisfies IN-0009's
separately-reviewable-PR decomposition (TLS-core → PacketConn dep → QUIC →
QPACK → H3) without cross-package review coupling. Spec of record
`context/specs/protocol-backlog-218-224.md` #219 criteria are preserved:
client-only, bounded, independently interop-tested, no stub.

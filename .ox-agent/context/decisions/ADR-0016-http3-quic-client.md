# ADR-0016: HTTP/3 client — pure-Oxl QUIC stack, layered stdlib packages, TLS-core prerequisite

Status: accepted (WI-0024, issue #219) — 2026-12-02

## Context

Issue #219 requires an HTTP/3 client in the oxl stdlib for `oxl test` parity
(`xh --http-version=3-prior-knowledge`). The WI-0023 architecture spike
(`work/archived/WI-0023-*/artifacts/quic-architecture-spike.md`) plus its
independent review (`quic-review.md`) established that safe implementation
requires: a datagram transport, a transport-independent TLS 1.3 core, RFC
9000/9001/9002 packet protection and recovery, QPACK, bounded parsing, and
an independent interop peer. Ratified inputs IN-0009, IN-0010, IN-0012,
IN-0013 resolved the open forks recorded in the spike.

## Decision

1. **Pure-Oxl implementation.** QUIC transport, TLS integration, QPACK, and
   HTTP/3 are written fresh in `.oxl` from RFC 9000, 9001, 9002, 9204, and
   9114. No external QUIC runtime library behind a shim. Rationale: preserves
   self-hosting across the C/LLVM/JS emit lanes with one behavior, keeps the
   TLS surface reviewable per ADR-0012, and avoids ABI/packaging/toolchain
   burden. An external library remains a test-only CI fixture matter, not a
   runtime dependency.
2. **Layered stdlib packages.** `std/net/quic` (connection, streams, packet
   protection, ACK/loss recovery), `std/net/qpack` (codec), and
   `std/net/http3` (H3 framing and client), with `std/net/http` gaining an
   h3 selection path mirroring the h2 precedent. Rejected: a single
   all-in-one `http3` package (review surface too large for separately
   reviewable PRs) and folding QUIC into the datagram transport package
   (couples to a parallel workstream's naming).
3. **Transport-independent TLS 1.3 core as its own prerequisite PR.** The
   `std/net/tls` handshake is refactored into a core that consumes/emits
   handshake bytes and receives explicit encryption-level keys; the existing
   TCP record layer becomes a thin adapter and the public TLS API is
   unchanged. QUIC feeds reassembled CRYPTO bytes to this core and owns
   Initial/Handshake/1-RTT packet protection. The core exposes the
   `quic_transport_parameters` extension (0x0039) and ALPN `h3` while
   preserving ADR-0012 certificate-chain, hostname, and trust verification
   unchanged — no duplicated verify logic in the QUIC layer.
4. **Unified UDP transport dependency, IPv4-only first.** QUIC consumes
   the ratified transport API (IN-0013) landing on a parallel branch —
   codenamed `PacketConn` in the inputs, realized as the
   `UDPConn`/`UDPAddr`/`listen_udp`/`dial_udp` surface; it is a dependency,
   not this work item's scope. No raw-fd public API.
5. **aioquic as the pinned CI interop peer (IN-0012).** An independently
   implemented QUIC/H3 peer (`tests/h3_server.py`, pinned aioquic) with a
   `tests/run.sh` lane matching the Node h2 lane: required and hard-fail in
   CI, skip locally when the peer is absent. Interop covers certificate and
   hostname validation, request/response headers and DATA, stream flow
   control, peer close, malformed packets, and resource bounds — no
   success-only smoke test.
6. **Conservative fixed caps and first profile (IN-0009).** Fixed library
   limits with documented errors for datagram size, CRYPTO/packet
   reassembly, ACK ranges, QPACK blocked streams, idle timeout, and PTO
   backoff; RFC 9000's 1200-byte Initial padding floor is mandatory.
   QPACK first profile is static-table + literal-only; dynamic table
   capacity is deferred behind an explicit unsupported error. No ECN or PMTU
   probing initially; no 0-RTT, no DATAGRAM frames, no client migration, no
   H3 server, single origin.
7. **PR decomposition.** (a) TLS-core refactor (prerequisite, own PR);
   (b) UDP transport — UDPConn/UDPAddr (external dependency, referenced); (c) QUIC
   transport RFC 9000/9001/9002; (d) QPACK; (e) HTTP/3 client +
   `std/net/http` integration + aioquic interop lane. Each lands as a
   separately reviewable PR in dependency order.

## Consequences

- `std/net/tls` gains an internal transport seam; its public client API and
  verification behavior are unchanged, so existing TLS consumers are
  unaffected until QUIC consumes the core.
- Three new stdlib packages plus tests; every parser/queue/reassembly buffer
  carries a reviewed bound and overflow error per the spike's bounds list.
- The aioquic lane makes `tests/run.sh` depend on a pinned Python fixture;
  CI installs it, local runs without it skip the lane (Node precedent).
- ADR-0012's documented non-constant-time caveat extends to QUIC's per-packet
  AEAD/header-protection operations; no stronger timing claim is made.
- Deferred-with-trigger: dual-stack IPv6, ECN, PMTU probing, QPACK dynamic
  table, 0-RTT, DATAGRAM, server/migration. Each needs its own decision
  before implementation.
- Supersedes nothing; extends ADR-0012 (TLS posture) and operationalizes
  ADR-0015's security-gate discipline for #219 now that the spike gate is
  satisfied.

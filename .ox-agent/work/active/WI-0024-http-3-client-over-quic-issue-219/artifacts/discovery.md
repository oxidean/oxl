# Discovery — HTTP/3 client over QUIC (#219 / WI-0024)

## Work-item intent

Add an HTTP/3 client to the oxl stdlib: `oxl test`/stdlib parity with
`xh --http-version=3-prior-knowledge`. Client-only: no H3 server, no 0-RTT,
no QUIC DATAGRAM frames, one origin, no client migration.

## Ratified decisions (answered inputs, binding)

- IN-0010: pure-Oxl implementation — no external QUIC runtime library.
  Preserves self-hosting across the C/LLVM/JS lanes and ADR-0012's
  reviewable-TLS posture.
- IN-0013 (IN-0011 cancelled, superseded): unified `PacketConn` UDP API,
  IPv4-only first. The UDP transport itself lands on a parallel branch —
  treat it as a dependency, not this work item's scope.
- IN-0012: CI interop peer is `aioquic` (Python, pip-installable), pinned.
- IN-0009: TLS 1.3 core refactor lands as its OWN prerequisite PR before the
  QUIC series; conservative fixed caps (datagram size, reassembly, ACK
  ranges, QPACK blocked streams, idle/PTO); Initial >=1200 B padding
  mandatory; QPACK static/literal-only first profile; no ECN/PMTU probing
  initially.

## Current baseline (verified in tree)

- `std/net/net.oxl` (439 lines): TCP open/connect/listen/accept/read/write/
  close only — no datagram API. UDP is absent on this branch.
- `std/net/tls/` (about 3227 lines: tls.oxl, handshake.oxl, record.oxl,
  wire.oxl, keys.oxl, tls12.oxl): TLS 1.3 client shipped per ADR-0012, with
  a pinned TLS 1.2 fallback in tls12.oxl. Record framing is stream-coupled —
  the spike (WI-0023 `quic-architecture-spike.md`) confirms the handshake
  cannot be fed QUIC CRYPTO bytes today; a transport-independent core
  refactor is prerequisite PR (a).
- `std/net/http2/` (conn.oxl, http2.oxl, about 2600 lines): frame/HPACK
  codec plus connection state machine shipped in #218 — the model for the
  H3 client surface and for interop test style.
- Crypto building blocks exist: AES, ChaCha20-Poly1305, HKDF, SHA-2,
  X25519, certificate verification (ADR-0012). QUIC needs packet protection
  (header protection, AEAD), key schedule, ACK/loss recovery — none exist.
- `tests/run.sh` Node h2 lane (around lines 408-520): starts
  `tests/http2_server.mjs`, hard-fails in CI when node is absent
  (`FAIL http2 interop: node is required in CI`), skips locally. The gRPC
  lane reuses the same pattern. The aioquic lane mirrors this: required in
  CI, skip-locally policy.
- `std/net/http` is the HTTP/1.1 client with `Url.secure`, `tlscfg`,
  proxy selection, redirects — the H3 client must surface through it or a
  sibling API per spec.

## Specs of record consulted

- `context/specs/protocol-backlog-218-224.md` — #219 acceptance criteria
  (client-only QUIC/TLS1.3/H3; architecture spike first; no stub/close
  until gates pass). This WI now IS that gate's implementation follow-up.
- `context/specs/implement-protocol-backlog-issues-218-224.md` — delivery
  contract for the parent backlog (one PR per ADR-0015 was for #218-#224;
  this WI's decomposition uses separately-reviewable PRs per IN-0009).
- ADR-0012 (TLS/x509 posture), ADR-0015 (protocol backlog delivery).
- WI-0023 archived artifacts: `quic-architecture-spike.md` (approved design
  gate), `quic-review.md` (independent review verdict), `spec.md`,
  `plan.md`, `brainstorm.md`.

## Constraints and risks

- Bootstrap/codegen lanes: C, LLVM, and JS emitters must all compile the new
  stdlib packages; pure-Oxl keeps this uniform, but every package must stay
  within the language surface the three lanes support (no FFI, no
  runtime-only builtins beyond rt.c veneers already ratified).
- Security review posture: packet parsing, CRYPTO reassembly, ACK ranges,
  stream queues, retransmission queues, QPACK blocked streams — every cap
  needs a bound and overflow behavior per the spike.
- UDP `PacketConn` lands elsewhere; this spec must name it as an external
  dependency with the ratified shape (unified PacketConn, IPv4-only).
- TLS refactor is security-critical: certificate verification, hostname
  checks, ALPN (`h3`), and `quic_transport_parameters` (0x0039) extension
  must be preserved exactly; no duplicated verify logic in the QUIC layer.
- JS lane: no silent UDP-over-TCP emulation; explicit unsupported result or
  documented transport per the spike's API decision.
- Crypto timing caveat from ADR-0012 carries over unless explicitly
  reopened (spike unresolved-decision #5 — folded into IN-0009's cap
  profile; no new crypto-timing claim is made).

## Test-lane pattern to mirror

Node h2 lane in `tests/run.sh`: peer process plus readiness probe plus
`with_timeout` plus grep-asserted test names plus CI-required/skip-locally
policy. aioquic peer = `tests/h3_server.py` (pinned aioquic) plus
`tests/h3_interop_test.oxl` plus run.sh lane; hard-fail when absent in CI.

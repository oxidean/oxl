---
covers:
  - std/net/tls/**
  - std/net/quic/**
  - std/net/qpack/**
  - std/net/http3/**
  - std/net/http/**
  - std/net/net.oxl
  - std/crypto/chacha20poly1305/**
  - tests/quic_*
  - tests/qpack_*
  - tests/h3_*
  - tests/tls/**
  - tests/run.sh
---

# HTTP/3 client over QUIC (#219)

## Intent

Ship a client-only HTTP/3 stack in the oxl stdlib so `oxl test`/stdlib reach
parity with `xh --http-version=3-prior-knowledge`. Pure-Oxl implementation
per ADR-0016 and inputs IN-0009/0010/0012/0013; layered packages
`std/net/quic`, `std/net/qpack`, `std/net/http3` plus an h3 selection path in
`std/net/http`. RFCs of record: QUIC transport RFC 9000, TLS 1.3
integration RFC 9001, recovery RFC 9002, QPACK RFC 9204, HTTP/3 RFC 9114,
compatible version negotiation RFC 9368, reserved-bit greasing RFC 9287.

## Scope

In scope: transport-independent TLS 1.3 core refactor; QUIC client
connection (Initial/Handshake/1-RTT packet protection, header protection,
key schedule, key update, ACK/loss recovery, congestion control, flow
control, stream limits, connection IDs, NEW_TOKEN, Retry, stateless-reset
detection, connection close); QPACK static/literal profile; H3 control,
unidirectional control (SETTINGS/GOAWAY/PRIORITY_UPDATE frames),
QPACK encoder and decoder streams, and bidirectional request streams
(HEADERS/DATA/trailers), with bounded frame parsing; push streams are
received and declined per RFC 9114 §4.6; `std/net/http` h3 selection;
deterministic RFC vectors; aioquic interop lane.

Out of scope (deferred-with-trigger, each needs its own decision): H3
server, 0-RTT, QUIC DATAGRAM, client migration, dual-stack IPv6, ECN, PMTU
probing, QPACK dynamic table, QPACK encoder beyond literal/static (client
may encode literal-only), server push, HTTP/3 priorities beyond default.

## External dependency

UDP transport lands on a parallel branch per IN-0013 — as implemented
it is `UDPConn`/`UDPAddr` (`listen_udp`/`dial_udp`/`sendto`/`recvfrom`,
`local_addr`/`remote_addr`, `set_recv_deadline_ms`, kernel
SO_RCVTIMEO-backed deadlines on the blocking pool, JS-lane natives trap
unsupported — never emulated). This spec consumes that contract: QUIC
uses addressed send/recv plus connect-mode, local/peer address, and
receive deadlines; it never touches raw fds, and the public QUIC API
does not expose UDPConn internals. Where the ratified "PacketConn"
name appears below it means this UDPConn/UDPAddr surface.

## PR decomposition (each separately reviewable, in order)

### PR (a) — transport-independent TLS 1.3 core refactor [prerequisite]

Refactor `std/net/tls` so the handshake consumes and emits handshake/CRYPTO
bytes and receives explicit encryption-level keys, with the existing TCP
record transport as a thin adapter. Public `tls` client API and all ADR-0012
verification behavior (chain build/verify, SAN hostname matching, ALPN,
trust roots, expiry) unchanged. New internal seam exposes:

- `Handshake` driver: feed received handshake bytes, emit outgoing flight
  bytes tagged by encryption level (Initial/Handshake/1-RTT — QUIC
  carries them in CRYPTO frames, not records), report
  completion/failure, surface alerts, and dispatch post-handshake
  messages (e.g. NewSessionTicket) at 1-RTT. A driver-level test must
  prove fragmented CRYPTO input across levels and level-tagged output
  before PR (c) is planned as mergeable.
- Key schedule access: secrets/keys for client_initial, client_handshake,
  and application traffic levels as QUIC packet-protection keys require.
- Extension hooks: ALPN selection (must offer `h3` for QUIC consumers)
  and `quic_transport_parameters` (0x0039) encode/decode.
- No record-layer types leak into the core; `tls.Conn` over TCP is
  reimplemented on the core with identical wire behavior.

Acceptance criteria:
- All existing `tests/tls/**` and HTTPS tests pass unmodified (behavior
  parity is the gate).
- New unit tests drive the core directly with recorded TLS 1.3 handshake
  transcripts (vectors derived from RFC 8446/8448 and the existing
  OpenSSL interop fixtures).
- The core accepts injected ALPN lists and emits/parses
  quic_transport_parameters; tests cover malformed extension rejection.
- No certificate-verification, hostname, or trust code is duplicated or
  weakened; `tls.Conn` TLS 1.2 fallback path (tls12.oxl) unaffected.

### PR (b) — UDP/PacketConn transport [external, referenced]

Owned by the parallel UDP workstream (IN-0013). This spec only fixes the
consumed contract: addressed datagram send/recv, connect-mode and
peer-address modes, local address, deadlines integrated with the runtime
scheduler, bounded receive buffer, truncation and unreachable-peer error
semantics, close. QUIC code must not merge before this contract lands.

### PR (c) — QUIC transport (RFC 9000/9001/9002)

`std/net/quic` client connection over PacketConn:

- Version negotiation (compatible, RFC 9368) and reserved-bit greasing
  (RFC 9287); version 1 (RFC 9000) as the only fully supported version.
- Long/short header parsing, connection IDs (`NEW_CONNECTION_ID`,
  `RETIRE_CONNECTION_ID`), Retry token handling, stateless-reset
  detection, Initial datagrams padded to >=1200 bytes (mandatory floor).
- Packet number spaces, header protection, Initial key derivation, AEAD
  packet protection at all three encryption levels, key update/rotation.
- CRYPTO stream reassembly across packet number spaces; TLS core consumes
  reassembled bytes.
- ACK frames with bounded range sets; loss detection and PTO with
  exponential backoff ceilings; conservative congestion control (NewReno
  per RFC 9002 is acceptable for v1).
- Flow control: connection and stream credit, MAX_DATA/MAX_STREAM_DATA/
  MAX_STREAMS updates, stream limits.
- Transport parameters encode/decode per RFC 9000 including
  quic_transport_parameters handoff to the TLS core; original-destination
  connection ID and retry-source-connection-id validation.
- Connection close (transport and application), idle timeout, and
  draining.

Acceptance criteria:
- Deterministic unit vectors: RFC 9000 varint, packet protection/key
  schedule vectors (RFC 9001 sample packets / RFC 9002 appendix where
  applicable), Retry, version negotiation, padding, CID lifecycle,
  stateless-reset, ACK/loss/PTO transitions.
- Every parser, reassembly buffer, ACK range set, stream queue,
  retransmission queue has a fixed conservative cap with a documented
  overflow error (IN-0009 cap profile; no config that disables a safety
  bound).
- Malformed-packet tests: truncation, bad AEAD, oversized frames,
  unknown frames, version mismatch — all fail closed with bounded work.
- Interop against the aioquic peer at the QUIC layer (handshake completes,
  CRYPTO delivered, streams echo) once PR (e)'s peer exists; earlier PRs
  gate on vectors plus a minimal aioquic handshake fixture.

### PR (d) — QPACK (RFC 9204)

`std/net/qpack` encoder/decoder. First profile: static table references
plus literal field lines with/without name reference; dynamic table
capacity fixed at 0 (encoder MUST NOT use dynamic table; decoder advertises
`SETTINGS_QPACK_MAX_TABLE_CAPACITY = 0` and rejects Set Dynamic Table
Capacity > 0 plus any dynamic-table instruction while capacity is 0).
Blocked-stream handling bounded; malformed references rejected.

Acceptance criteria:
- RFC 9204 static-table vectors and encoder/decoder round-trip tests.
- Malformed QPACK: invalid prefix integers, truncated strings, blocked-
  stream overrun, dynamic-table instruction with zero capacity — all
  rejected with bounded work.
- QPACK-encoded header lists feed PR (e)'s H3 client; encoder output is
  literal/static only.

### PR (e) — HTTP/3 client + `std/net/http` integration + interop lane

`std/net/http3`: control stream (SETTINGS with required H3 defaults,
GREASE, GOAWAY, PRIORITY_UPDATE), the mandatory QPACK encoder and
decoder unidirectional streams (RFC 9114 §4.2 — encoder stream carries
literal/static-table instructions only per the PR (d) profile; decoder
stream acknowledges insertions and unblocks QPACK-blocked streams),
request streams (HEADERS + DATA + trailers), QPACK decode on response
HEADERS, bounded frame parsing, stream cancellation via STOP_SENDING
/RESET_STREAM, push stream receipt declined via STOP_SENDING +
RESET_STREAM, GOAWAY handling, H3 error mapping to `err` values.
`std/net/http`: `http_version` accepts `"3"` (ALPN `h3` over QUIC for
`https://`, `"3-prior-knowledge"` for cleartext h3) alongside the
existing `"2"` forms. Transport is chosen BEFORE TLS ALPN: an h3
selection dials QUIC and there is no h2/http1.1 fallback on that
connection; non-h3 selections keep the existing TCP ALPN fallback
unchanged. Alt-Svc discovery is out of scope (explicit selection
only). No silent downgrade to cleartext.
Interop: `tests/h3_server.py` pins aioquic (version + hash recorded in
the file header and CI setup), `tests/h3_interop_test.oxl` exercises
request/response headers and DATA, trailers, concurrent streams, flow
control, peer close, and certificate/hostname validation against the
peer's test certificate; `tests/run.sh` gains a lane matching the Node
h2 pattern — required and hard-fail in CI, skip locally when
`aioquic`/`python3` is absent.

Acceptance criteria:
- `oxl test tests/h3_interop_test.oxl` passes against the pinned aioquic
  peer on loopback, including TLS certificate and hostname validation
  (no insecure-skip path in tests except an explicit Config.verify
  override fixture).
- Cleartext prior-knowledge h3 and TLS ALPN h3 both exercised; ALPN
  negotiation prefers h3 only when both sides offer it.
- Malformed H3 frames and oversized header blocks bounded and rejected.
- Full `bash scripts/stage0.sh && tests/run.sh ./target/oxl` green on
  C/LLVM/JS lanes; no lane emits UDP-over-TCP emulation (JS lane returns
  an explicit unsupported error or documented transport).

## Cross-cutting contracts

- Bounded everything: every queue, reassembly buffer, frame parser, string
  decode, and peer-driven allocation has a fixed cap and a distinct error.
- Fail closed: malformed input never panics, never blocks indefinitely,
  never silently truncates.
- ADR-0012 verification posture is inherited unchanged; QUIC adds no new
  trust decisions.
- No AI/attribution concerns; conventional commits per repo rules.
- JS lane: pure-Oxl code compiles; UDP absence produces an explicit
  unsupported error at the PacketConn boundary, never emulation.

## Test strategy summary

1. Unit vectors per layer (varint, packet protection, key schedule, ACK/PTO,
   QPACK) — deterministic, no network.
2. aioquic interop fixtures for handshake, streams, and H3 semantics —
   hard-fail in CI when the peer is absent, skip locally (Node h2 lane
   precedent, IN-0012).
3. Negative suites: malformed packets/frames/headers, cap overflows,
   certificate/hostname failures, deadline/idle-timeout behavior.
4. Full-repo gate `bash scripts/stage0.sh && tests/run.sh ./target/oxl`
   on every PR; bootstrap regeneration only if compiler sources change
   (stdlib-only changes do not).

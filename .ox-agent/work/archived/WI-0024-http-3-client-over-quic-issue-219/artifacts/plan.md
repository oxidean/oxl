# Multi-stage plan — HTTP/3 client over QUIC (#219 / WI-0024)

Source spec: `artifacts/spec.md` (promoted `context/specs/http3-quic-client.md`),
ADR-0016, inputs IN-0009/0010/0012/0013. Pipeline stages beyond planning
(validate/implement) are out of scope for this work item run; this plan is
the handoff for implementation work items.

## Stage map (PR decomposition, dependency order)

### Stage 0 — prerequisite: UDP transport contract freeze [external]

- Dependency: parallel UDP workstream (IN-0013). Not implemented here.
- Gate: the landed UDP transport API (`UDPConn`/`UDPAddr`/`listen_udp`/
  `dial_udp`, codenamed `PacketConn` in IN-0013) matches the consumed
  contract in spec.md (send/recv datagrams, deadlines, bounded buffer,
  IPv4-only, explicit errors); if shape differs, land a thin adapter
  inside `std/net/quic` before Stage 2 merges.
- Risk if skipped: QUIC code written against an imagined API.

### Stage 1 — PR (a): transport-independent TLS 1.3 core

- Scope: `std/net/tls` internal refactor; public API unchanged; new
  handshake/key-schedule seam; ALPN + `quic_transport_parameters` (0x0039)
  extension hooks; TCP record layer becomes thin adapter.
- Depends on: nothing (lands first, independently reviewable).
- Tests: all existing `tests/tls/**` + HTTPS tests unmodified; new core
  unit tests with recorded transcripts; extension encode/decode vectors.
- Gate: full suite green; TLS security review of the refactor (it touches
  verification-adjacent code paths even though verify logic is untouched).
- Exit: merged prerequisite PR.

### Stage 2 — PR (c): QUIC transport

- Scope: new `std/net/quic` — long/short header parse, version negotiation
  + greasing, Initial padding >=1200B, CID lifecycle, Retry, stateless
  reset, three encryption levels, header protection (needs a raw
  ChaCha20 block/mask primitive exported from
  std/crypto/chacha20poly1305 — the existing block fn is private;
  AES-128/256 paths reuse public aes.encrypt_block), key schedule/update,
  CRYPTO reassembly into TLS core, ACK ranges, loss/PTO/congestion (NewReno
  acceptable), flow control, transport parameters, close/idle/drain.
- Depends on: Stage 1 (TLS core), Stage 0 (UDP transport).
- Tests: RFC 9000/9001/9002 deterministic vectors; malformed-packet
  negatives; cap-overflow tests; minimal aioquic handshake fixture if the
  peer lands early, else vectors-only gate with interop deferred to Stage 4.
- Gate: vectors green; security review of packet parsing/protection and
  every bound; full suite.
- Exit: merged QUIC PR.

### Stage 3 — PR (d): QPACK

- Scope: new `std/net/qpack` — static-table + literal profile; dynamic
  capacity fixed 0; decoder rejects dynamic-table instructions and
  over-capacity blocked streams.
- Depends on: nothing technical (can parallel Stage 2), but lands after it
  for review ordering.
- Tests: RFC 9204 vectors, round-trip, malformed-input negatives, cap
  tests.
- Gate: vectors + negatives green; bounded-work review.
- Exit: merged QPACK PR.

### Stage 4 — PR (e): HTTP/3 client + integration + interop lane

- Scope: `std/net/http3` (control/request streams, SETTINGS, bounded frame
  parsing, QPACK decode, STOP_SENDING/RESET_STREAM, GOAWAY); `std/net/http`
  h3 selection (prior-knowledge cleartext + ALPN h3, fallback preserved);
  `tests/h3_server.py` pinned aioquic + `tests/h3_interop_test.oxl` +
  `tests/run.sh` lane (CI hard-fail, local skip).
- Depends on: Stages 1-3.
- Tests: interop (headers/DATA/trailers/concurrency/flow control/close/
  cert+hostname validation), malformed H3 negatives, deadline/idle,
  three-lane compile.
- Gate: aioquic interop green; full `bash scripts/stage0.sh &&
  tests/run.sh ./target/oxl` on C/LLVM/JS; independent review; CI green
  incl. aioquic lane.
- Exit: merged H3 PR; #219 acceptance met.

## Cross-stage gates

- Every stage: conventional commits, no AI attribution, `oxl test`-level
  focused tests plus full suite before merge.
- Security-sensitive reviews: Stage 1 (TLS seam), Stage 2 (packet
  protection/parsing/bounds), Stage 4 (interop + verification path).
- Bootstrap regeneration only if compiler/runtime C sources change;
  stdlib-only stages skip it.
- No stage may claim partial interop as done; #219 stays open until Stage
  4's aioquic lane is green in CI (per protocol-backlog spec of record).

## Risks and assumptions

- UDP transport shape is assumed per IN-0013; drift handled by Stage 0 gate.
- aioquic pinned version must be recorded in `tests/h3_server.py` header
  and CI setup; license BSD-3-Clause noted in ADR-0016.
- TLS-core refactor is the highest-risk stage (touches shipped 1.3/1.2
  paths); behavior-parity tests are its primary gate.
- QUIC is the largest stage; if it must split, natural seam is
  packet-protection/keys vs recovery/streams — but prefer one PR per spec.
- Assumption: `.oxl` language surface suffices for all layers (no new
  rt.c veneers anticipated; if one is needed it lands in the consuming
  stage with its own review).

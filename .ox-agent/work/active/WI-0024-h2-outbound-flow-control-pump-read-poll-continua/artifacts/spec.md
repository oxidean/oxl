# Spec — h2: outbound flow-control pump + read-poll + CONTINUATION

Status: implemented (closes #237, closes #240)

## Problem

- `std/net/http2.Conn.send_data` is a single-frame primitive that
  errors once the flow-control window is exhausted. The existing
  `send_body` pump helped `std/net/http`, but gRPC (and third-party
  transports like oxttp) write incrementally and had to hard-cap at
  ~60 KiB (`MAX_OUTBOUND_BYTES`).
- The pump itself was latently broken: it waited inside `read_event`,
  which consumes WINDOW_UPDATEs internally and only returns
  *deliverable* events — window credit never woke the writer.
- No read-readiness primitive existed; multiplexing workers could not
  ask "would a read block?" without sentinel-error hacks.
- CONTINUATION reassembly existed but was unproven against a real peer.

## Decisions

- **Pump model: block-in-read, no internal DATA buffer.** The caller's
  payload is the backlog; the pump loops on
  min(conn_send_window, stream.send_window, peer_max_frame_size) and
  waits inside `read_event` when it hits zero. Nothing is buffered on
  the send side beyond what the caller already materialized.
- **Bound.** While waiting, non-window frames are queued into
  `pending_events` — capped at 100 events / 65536 bytes; overflow
  errors as "pending event limit exceeded" (pre-existing policy).
- **Wake path.** `Conn.pump_wait` flag: when set, `read_event`
  returns a synthetic `kind == 8` Event for each WINDOW_UPDATE after
  applying the increment, so the pump re-evaluates its windows. Normal
  consumers never see kind-8 events (flag only set inside the pump);
  leaking one would break `http.client`'s `stream_id != id` guard on
  conn-level (stream 0) updates.
- **Abort semantics.** RST_STREAM on the stream, GOAWAY excluding the
  stream, read errors, or the conn deadline all fail the write.
- **APIs added:**
  - `Conn.send_stream_data(id, payload) -> err` — pumped write
    without END_STREAM (paired with `send_data(_, empty, true)` or
    `send_body` to close). `send_body` now shares `pump_data`.
  - `Conn.readable() -> bool` — queued events or socket bytes pending.
  - `Conn.poll_read(timeout_ms) -> [int, err]` — 1 readable / 0
    timeout / err; clamped to the conn read deadline; errors on
    fd-less (in-memory) transports and negative timeouts.
- **`rt_sock_poll(fd, tmo_ms)`** — new runtime primitive
  (poll(2)/select(), 1 readable / 0 timeout / -errno), declared in
  `runtime/rt.h`, registered in `bootstrap/codegen/llvm.oxl`, trap
  stubs in the JS runtimes. Chosen over read+stash because it is
  non-consuming — safe under TLS (it reports *ciphertext* pending,
  documented; buffered plaintext is still possible while the socket
  looks idle) and under any io.ReadWriter.
- **gRPC:** `send_message` pumps the whole 5-byte-prefixed frame via
  `send_stream_data`; `MAX_OUTBOUND_BYTES` and its window pre-checks
  removed — the ~60 KiB per-call ceiling is lifted.
- **CONTINUATION:** reassembly already existed conn-level (HEADERS
  fragment + CONTINUATION loop); verified against a real nghttp2 peer
  whose response header block exceeds MAX_FRAME_SIZE. Bound stays
  `local_max_header_list` (65536) — "header block too large" on
  overflow, also covered by a new flood unit test.

## Tests

- `tests/http2_conn_test.oxl`: WINDOW_UPDATE-driven resume,
  conn-window wait (>65535), RST mid-pump abort, CONTINUATION
  reassembly (3-way split) and its byte cap, readable/poll_read on a
  buffer conn.
- `tests/http2_flow_test.oxl` (new, node fixture on h2_port+7):
  200KiB body through a 1024-byte advertised stream window; 20KiB
  response header forcing a real CONTINUATION split; poll_read/
  readable would-block and readiness over a real socket.
- `tests/grpc_interop_test.oxl`: 100KiB client-stream message —
  exceeds the 65535 connection window end-to-end.
- Fixture: `tests/http2_server.mjs` takes an optional 6th arg —
  a small-window server with `/`, `/delay`, `/stall`, `/big-headers`.

#!/usr/bin/env python3
# tests/h3_server.py — HTTP/3 interop peer for the oxl client.
# aioquic's H3Connection is the reference implementation side of the
# exchange: the oxl h3 stack is only proven by a peer that did not
# grow out of the same code.
#
#   h3_server.py <port> <chain.pem> <key.pem> <readyfile>
#
# Routes:
#   GET /           -> 200 "hello h3" (content-length set)
#   GET /big        -> 200 + 200KB body (flow-control exercise)
#   GET /trailers   -> 200 + DATA + trailing HEADERS (x-trailer)
#   GET /status404  -> 404 short body
#   POST /echo      -> 200 echo of the request body
#   GET /goaway     -> 200 then GOAWAY (client already got its answer)
#
# Requires: aioquic==1.9.2 (pinned — H3Connection/send_headers API).
# aioquic's "quic" logger goes to stderr — run.sh captures it for
# post-mortem debugging.
import asyncio
import logging
import sys

logging.basicConfig(level=logging.DEBUG)

from aioquic.asyncio import serve
from aioquic.asyncio.protocol import QuicConnectionProtocol
from aioquic.h3.connection import H3Connection
from aioquic.h3.events import DataReceived, HeadersReceived
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.events import ProtocolNegotiated

assert __import__("aioquic").__version__ == "1.9.2", "aioquic==1.9.2 required"

BODY_HELLO = b"hello h3"
BODY_BIG = b"b" * (200 * 1024)


class H3Proto(QuicConnectionProtocol):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self._h3 = None
        self._bodies = {}

    def quic_event_received(self, event):
        if isinstance(event, ProtocolNegotiated):
            self._h3 = H3Connection(self._quic)
        if self._h3 is None:
            return
        for h3_event in self._h3.handle_event(event):
            if isinstance(h3_event, HeadersReceived):
                self._headers(h3_event)
            elif isinstance(h3_event, DataReceived):
                sid = h3_event.stream_id
                req = self._bodies.setdefault(sid, {"path": b"/", "data": b""})
                if isinstance(req, dict):
                    req["data"] += h3_event.data
                if h3_event.stream_ended:
                    self._respond(sid)
            elif getattr(h3_event, "stream_ended", False):
                self._respond(h3_event.stream_id)

    def _headers(self, ev):
        # a client-sent trailer would re-enter here; unreachable today —
        # this client only sends DATA after its request headers
        hdrs = dict(ev.headers)
        self._bodies[ev.stream_id] = {"path": hdrs.get(b":path", b"/"), "data": b""}
        if ev.stream_ended:
            self._respond(ev.stream_id)

    def _respond(self, sid):
        req = self._bodies.pop(sid, {"path": b"/", "data": b""})
        path = req["path"] if isinstance(req, dict) else b"/"
        body_in = req.get("data", b"") if isinstance(req, dict) else b""
        if path == b"/echo":
            self._send(sid, 200, body_in, [(b"content-type", b"application/octet-stream")])
        elif path == b"/big":
            self._send(sid, 200, BODY_BIG, [])
        elif path == b"/trailers":
            self._h3.send_headers(
                stream_id=sid,
                headers=[(b":status", b"200"), (b"content-length", b"3")],
            )
            self._h3.send_data(stream_id=sid, data=b"abc", end_stream=False)
            self._h3.send_headers(
                stream_id=sid,
                headers=[(b"x-trailer", b"yes")],
                end_stream=True,
            )
            self.transmit()
        elif path == b"/status404":
            self._send(sid, 404, b"not found", [])
        elif path == b"/goaway":
            self._send(sid, 200, BODY_HELLO, [])
            self._h3.send_goaway()
            self.transmit()
        else:
            self._send(sid, 200, BODY_HELLO, [(b"content-type", b"text/plain")])

    def _send(self, sid, status, body, extra):
        hdrs = [(b":status", str(status).encode())]
        hdrs += extra
        if status == 200 and len(body) < 64 * 1024:
            hdrs.append((b"content-length", str(len(body)).encode()))
        self._h3.send_headers(stream_id=sid, headers=hdrs, end_stream=False)
        self._h3.send_data(stream_id=sid, data=body, end_stream=True)
        self.transmit()


async def amain(port, chain, key, readyfile):
    cfg = QuicConfiguration(is_client=False, alpn_protocols=["h3"])
    cfg.load_cert_chain(chain, key)
    server = await serve("127.0.0.1", port, configuration=cfg, create_protocol=H3Proto)
    with open(readyfile, "w") as fh:
        fh.write("ready\n")
    try:
        await asyncio.Event().wait()
    finally:
        server.close()


def main():
    port, chain, key, readyfile = int(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]
    asyncio.run(amain(port, chain, key, readyfile))


if __name__ == "__main__":
    main()

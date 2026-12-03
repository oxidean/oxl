import fs from "node:fs";
import http2 from "node:http2";
import https from "node:https";
import http from "node:http";

const h2cPort = Number(process.argv[2]);
const h2tlsPort = Number(process.argv[3]);
const h1tlsPort = Number(process.argv[4]);
const h1Port = Number(process.argv[5]);
const key = fs.readFileSync("tests/tls/server-key.pem");
const cert = fs.readFileSync("tests/tls/server.pem");
const respond = (stream, headers) => {
  // client resets and abrupt socket teardown surface as 'error'
  // events; without listeners node treats them as fatal
  stream.on("error", () => {});
  stream.session.on("error", () => {});
  if (headers[":path"] === "/stall") return;
  if (headers[":path"] === "/goaway-accepted") {
    stream.session.goaway(0, stream.id);
    stream.respond({ ":status": 200, "content-type": "text/plain" });
    stream.end("accepted");
    return;
  }
  stream.respond({ ":status": 200, "content-type": "text/plain" }, { waitForTrailers: true });
  stream.on("wantTrailers", () => stream.sendTrailers({ "x-check": "done" }));
  stream.end("abc");
};
const h2c = http2.createServer();
h2c.on("stream", respond);
h2c.listen(h2cPort, "127.0.0.1");
const h2tls = http2.createSecureServer({ key, cert, allowHTTP1: true, ALPNProtocols: ["h2", "http/1.1"] });
h2tls.on("stream", respond);
h2tls.listen(h2tlsPort, "127.0.0.1");
const h1tls = https.createServer({ key, cert, ALPNProtocols: ["http/1.1"] }, (_req, res) => res.end("http/1.1"));
h1tls.listen(h1tlsPort, "127.0.0.1");

const h1 = http.createServer((_req, res) => res.end("http/1.1"));
h1.listen(h1Port, "127.0.0.1");

// Flow-control fixture: a tiny advertised stream window forces the
// client through WINDOW_UPDATE-gated sends, and oversized response
// headers exceed the peer's max frame size so nghttp2 must split the
// block across HEADERS + CONTINUATION frames.
const flowPort = Number(process.argv[6] || 0);
if (flowPort) {
  const BIG_HEADER = "b".repeat(20000);
  const flowRespond = (stream, headers) => {
    stream.on("error", () => {});
    stream.session.on("error", () => {});
    const path = headers[":path"];
    if (path === "/stall") return;
    if (path === "/delay") {
      setTimeout(() => {
        if (!stream.destroyed) {
          stream.respond({ ":status": 200, "content-type": "text/plain" });
          stream.end("late");
        }
      }, 700);
      return;
    }
    if (path === "/big-headers") {
      stream.respond({ ":status": 200, "content-type": "text/plain", "x-big": BIG_HEADER });
      stream.end("ok");
      return;
    }
    // default: consume the request body, then ack it — exercises the
    // outbound pump against a peer that drains slowly under a tiny
    // stream window.
    let received = 0;
    stream.on("data", (chunk) => {
      received += chunk.length;
    });
    stream.on("end", () => {
      if (stream.destroyed) return;
      stream.respond({ ":status": 200, "content-type": "text/plain", "x-received": String(received) });
      stream.end("ok");
    });
  };
  const flow = http2.createServer({ settings: { initialWindowSize: 1024 } });
  flow.on("stream", flowRespond);
  flow.listen(flowPort, "127.0.0.1");
}

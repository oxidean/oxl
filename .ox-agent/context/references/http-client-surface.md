# std/net/http client surface (WI-0033 discovery, issue #298)

Map of the client-side API in `std/net/http` for the work item
"custom request headers from user code". oxl has no decl-level
visibility (docs/specs/2026-11-06-0111-package-system/shape.md) —
"public" vs "private" is a documentation convention, so the gap in
issue #298 is an *undocumented* surface, not an enforced one.

## Files

- `std/net/http/http.oxl` (~486 lines) — server (`serve`, `Handler`,
  `Resp`, `ReqRead`), `parse_url`, `Client{tmo, tlscfg}`,
  `new_client(tmo)`, flat `Client.request/get/post` and package-level
  `get`/`post`, `CLIENT_MS` (30s default budget), `has_crlf`.
- `std/net/http/client.oxl` (~1822 lines) — the rich path:
  `Header{name, value}`, `Request{method, url, headers, body,
  redirects, decompress, proxy, http_version}`,
  `Response{status, reason, headers, body, ctype, chunked, trailers}`,
  `request_get(url)`, `request_post(url, ctype, body)`,
  `basic_auth`/`bearer_auth`, `Client.do` (redirect loop),
  `Client.do_once` → `do_once_http1` / `do_once_h2` / `do_once_h3`
  selected by `Request.http_version`.

## Request policy fields (client.oxl:56-72)

- `redirects`: -1 = CLIENT_REDIRECTS (10), 0 = never follow, >0 = hop
  budget. Legacy flat path uses 0.
- `decompress`: advertise `accept-encoding: gzip` + gunzip response.
  Legacy flat path: false.
- `proxy`: "" = env lookup (proxy_from_env + NO_PROXY + loopback
  carve-out), "direct" = bypass, else an http:// proxy URL.
  Legacy flat path: "direct".
- `http_version`: "" = HTTP/1.1; "2"/"2-prior-knowledge"/"3"/
  "3-prior-knowledge" select the h2/h3 stacks.

## Validation already in place (all enforced inside `do`)

- `managed_header` (client.oxl:439) — host, content-length,
  connection, transfer-encoding, keep-alive, upgrade, te, trailer,
  proxy-authorization, proxy-connection are client-owned; caller
  values are rejected before the wire.
- `header_value_ok` (client.oxl:464) — names must be RFC 7230 token
  chars (`is_tchar`); values reject all CTLs other than HTAB — DEL
  (0x7F) is rejected.
- `do_once_http1` (client.oxl:1421-1433) and `valid_http2_request`
  (client.oxl:950-980) run these checks on `req.headers` for every
  protocol path — caller-supplied headers are already validated at
  dispatch time.
- `has_crlf` (http.oxl:74) — `Client.request` drops a ctype carrying
  CR/LF rather than erroring (legacy behavior).

## Existing callers

- `tests/httpclient_rich.oxl` — acceptance suite for the rich path:
  raw-listener fake server echoes request heads; already calls
  `request_get`/`request_post`, mutates `.headers`/`.proxy`/
  `.http_version`, and drives `cl.do`. The header-injection negatives
  (managed name, CR/LF value, CTL value, non-token name) are covered
  there.
- `tests/httpclient_test.oxl` — flat `get`/`post` against real
  `serve()` on loopback plus raw responders for framing edges.

## Gap (issue #298)

No *documented* constructor for a `Request` carrying caller headers:
`request_get`/`request_post` are helper-shaped names that turn the
rich defaults ON (redirects -1, decompress true, env proxy) — the
opposite of the legacy flat policy. A caller wanting legacy behavior
must hand-write the full 8-field struct literal (struct literals are
exhaustive in oxl). Issue asks for a public builder with legacy
defaults + documented `Client.do` usage; WI-0035 (AWS SDK) consumes
this for `X-Amz-Target`/SigV4 headers.

## Specs of record touching this scope

- `context/specs/protocol-backlog-218-224.md` and
  `implement-protocol-backlog-issues-218-224.md` — cover
  `std/net/http/**`; scoped to h2/websocket/grpc deliveries, additive
  header construction conforms.
- `context/specs/http3-quic-client.md` and
  `http-3-client-over-quic-issue-219.md` — cover `std/net/http/**`
  for the h3 selection path in `do_once`; unchanged by this work.

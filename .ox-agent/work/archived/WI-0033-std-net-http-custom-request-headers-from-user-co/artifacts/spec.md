---
covers:
  - std/net/http/client.oxl
  - std/net/http/http.oxl
  - tests/httpclient_rich.oxl
---

# WI-0033 spec — std/net/http: custom request headers from user code (issue #298)

## Intent

Give `std/net/http` callers a documented way to build a `Request`
carrying caller-supplied headers and dispatch it through `Client.do`,
so header-driven HTTP APIs (AWS JSON 1.0 `X-Amz-Target`, SigV4
`Authorization`/`x-amz-date`/`x-amz-content-sha256`, conditional and
idempotency headers) are reachable in-process — per ADR-0017 /
decision IN-0016 (option A).

## Contracts

### New: `fn build_request(method: str, url: str, headers: []Header, body: str) -> Request`

Defined in `std/net/http/client.oxl` beside `request_get`/
`request_post`. Returns a `Request` with:

- `method`, `url`, `headers`, `body` — taken as given (nil-slice
  headers allowed; an empty `headers` slice produces the same wire
  shape as `Client.request` with no ctype).
- `redirects: 0` — never follow (legacy flat default).
- `decompress: false` — no accept-encoding advertisement, no gunzip.
- `proxy: "direct"` — env proxies bypassed (legacy flat default).
- `http_version: ""` — HTTP/1.1 path.

The function performs NO validation: `Client.do` remains the single
enforcement point (headers are mutable after construction, so
do-time checks can never be amortized). Callers tune policy by
mutating the returned struct's fields before `do`.

### Documented public surface (doc comments, no code change)

- `struct Header { name: str, value: str }` — one header pair.
- `struct Request { method, url, headers, body, redirects,
  decompress, proxy, http_version }` — field docs already describe
  policy values.
- `struct Response { status, reason, headers, body, ctype, chunked,
  trailers }` and `fn (r ref Response) header(name) -> str`.
- `fn (cl ref Client) do(req: Request) -> [Response, err]` — the
  dispatch entry; redirect budget via `Request.redirects`.
- `fn request_get(url: str) -> Request`,
  `fn request_post(url: str, ctype: str, body: str) -> Request` —
  rich-defaults constructors (redirects -1, decompress true, env
  proxy).
- `fn basic_auth(user, pass) -> Header`,
  `fn bearer_auth(token) -> Header` — auth header helpers.

### Unchanged

`get`, `post`, `new_client`, `Client.request`, `Client.get`,
`Client.post`, `serve`, `Resp`, `Handler`, `ReqRead`, `Url`,
`parse_url`, `CLIENT_MS`, `CLIENT_REDIRECTS` — behavior and docs
untouched.

## Validation semantics (existing, now documented as the contract)

Inside `do`, for every caller header on every protocol path
(h1/h2/h3):

- managed names rejected: host, content-length, connection,
  transfer-encoding, keep-alive, upgrade, te, trailer,
  proxy-authorization, proxy-connection.
- names must be RFC 7230 token chars; values reject all CTLs other
  than HTAB — DEL (0x7F) is rejected — CR/LF injection is a
  request-smuggling primitive and errors rather than being sanitized.

## Test plan

Extend `tests/httpclient_rich.oxl` (raw-listener fake server already
echoes request heads):

1. `build_request` GET with custom headers (`x-amz-target`,
   `authorization` via `bearer_auth`, `x-custom`) — echoed head shows
   all caller headers plus managed `host:`/`connection: close`; no
   `accept-encoding` (decompress off), no redirect following.
2. `build_request` POST with body — `content-length` equals body
   length; `content-type` rides as an ordinary caller header.
3. Managed-name rejection: `build_request` with a `host` or
   `content-length` header → `do` errs.
4. Injection negatives: CR/LF or CTL in value, non-token name →
   `do` errs.
5. Legacy parity: `build_request`-built GET on the redirect endpoint
   delivers the 302 (redirects 0), contrasting `request_get`'s -1
   follow.

## Acceptance criteria

- `build_request` exists with the exact signature above and the
  four pinned policy defaults.
- All listed validation negatives error inside `do` (no new check
  code added).
- New test assertions pass under `tests/run.sh ./target/oxl`.
- `bootstrap/stage0/oxl.c` regenerated in the same PR.
- `get`/`post`/`new_client`/`Client.request` byte-identical.

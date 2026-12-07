# ADR-0017: std/net/http public request construction — `build_request` with legacy defaults, do-time validation

Status: accepted (WI-0033, issue #298, decision IN-0016) — 2026-12-07

## Context

`std/net/http`'s flat client surface (`get`, `post`,
`Client.request`/`get`/`post`) gives callers no way to attach request
headers, which blocks every header-driven API (AWS JSON 1.0
`X-Amz-Target`, SigV4 `Authorization`/`x-amz-date`/
`x-amz-content-sha256`, conditional/idempotency headers). The rich
machinery already exists — `Header`, `Request` with policy fields,
and `Client.do` — but had no documented constructor carrying caller
headers under the legacy-flat policy: `request_get`/`request_post`
turn the rich defaults ON (redirects -1, decompress true, env proxy),
and the only alternative was an exhaustive 8-field struct literal.
WI-0035 (AWS SDK) compiles against whatever signature ships.

## Decision

1. **`fn build_request(method: str, url: str, headers: []Header, body: str) -> Request`**
   is the documented request constructor. It takes caller headers
   verbatim and pins the legacy-flat policy — `redirects: 0`,
   `decompress: false`, `proxy: "direct"`, `http_version: ""` — so
   `cl.do(build_request(...))` is semantically identical to the flat
   API plus headers. `request_get`/`request_post` remain the
   rich-defaults constructors.
2. **Validation stays in `Client.do`, not the builder.** `do` (via
   `do_once_http1`/`valid_http2_request`) already rejects
   client-managed names (`managed_header`) and malformed names/values
   (`is_tchar`/`header_value_ok`) on every protocol path, and must
   re-check regardless because `Request.headers` is mutable after
   construction. A bare `Request` return matches the
   `request_get`/`request_post` precedent and keeps one error
   surface. (IN-0016, option A over eager `[Request, err]`.)
3. **The documented client surface** is `Header`, `Request`,
   `Response`, `Client.do`, `build_request`, `request_get`,
   `request_post`, `basic_auth`, `bearer_auth` — plus the unchanged
   flat API (`get`, `post`, `new_client`, `Client.request`,
   `Client.get`, `Client.post`). oxl has no decl-level visibility,
   so "public" is the documented contract, not an enforced boundary;
   doc comments now draw that line explicitly.

## Consequences

- Header-driven APIs (DynamoDB via `X-Amz-Target`, SigV4-signed
  requests, `If-Match`, idempotency keys) become reachable in one
  in-process call.
- Callers needing redirect/gzip/proxy policy mutate the returned
  `Request` fields (exhaustive literal stays available).
- No change to emitted wire behavior of the legacy API; the only
  new code is the constructor plus doc comments. `bootstrap/stage0/
  oxl.c` regenerates in the same PR per CONTRIBUTING.md.

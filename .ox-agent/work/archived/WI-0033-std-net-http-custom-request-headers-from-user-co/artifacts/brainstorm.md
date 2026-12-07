# WI-0033 brainstorm — public request-construction surface (issue #298)

## Problem

`std/net/http` clients cannot attach caller headers: `get`/`post`/
`Client.request` build a `Request` with only an optional
`content-type`. The rich machinery (`Header`, `Request`,
`Client.do`) exists but has no documented constructor carrying
caller headers under the legacy-flat policy defaults. AWS JSON 1.0
APIs (DynamoDB `X-Amz-Target`), SigV4 (`Authorization`, `x-amz-date`,
`x-amz-content-sha256`), conditional requests, idempotency keys are
all unreachable.

## Option space

### A — `build_request(method, url, headers, body) -> Request` (recommended)

One package-level constructor on `client.oxl`, next to
`request_get`/`request_post`:

- fields: `method`, `url`, `body`, `headers` taken as given;
  `redirects: 0`, `decompress: false`, `proxy: "direct"`,
  `http_version: ""` — identical policy to `Client.request`'s
  internal literal, so `cl.do(build_request(...))` has exactly the
  flat-API semantics plus headers.
- header validation is NOT duplicated: `do` already rejects managed
  names and non-token/CTL-poisoned names/values on every protocol
  path (do_once_http1, valid_http2_request). A constructor that
  returns a bare `Request` matches `request_get`/`request_post`
  precedent and keeps one error surface — `cl.do` is where wire
  safety is enforced anyway (a caller can mutate `req.headers` after
  any build, so `do` must always re-check regardless).
- `Client.do`, `Request`, `Header`, `Response`, `basic_auth`,
  `bearer_auth` get doc comments declaring them the supported
  surface; `request_get`/`request_post` stay as the rich-defaults
  constructors.

Tradeoff: a bad header surfaces at `do` time, not at build time —
acceptable because `do`'s errors already name the offending header
and every retry/hop re-validates.

### B — `build_request(...) -> [Request, err]` (eager validation)

Same constructor but runs `managed_header` + `header_value_ok` at
build and returns `[Request, err]`.

- Pro: fail-fast for callers assembling headers once.
- Con: two error surfaces for the identical check; diverges from the
  `request_get`/`request_post` shape; `do` must still re-validate
  (mutable headers), so the check is never amortized away. Callers
  like the AWS SDK gain an extra `if e != nil` that can only fire on
  programmer error.
- Rejected: deferred validation is the codebase's existing contract
  and keeps the signature identical in shape to the issue's example.

### C — no new function; document `request_get`/`request_post` + field mutation

- Con: those constructors turn rich defaults ON (redirects -1,
  decompress true, env proxy) — callers must then zero three fields
  to recover legacy semantics, and struct literals are exhaustive so
  every field is in their hands anyway. Doesn't satisfy "defaults
  matching today's legacy behavior" from the issue. Rejected.

### D — variadic/options builder (`new_request(url).header(...)` etc.)

- oxl has no variadics or optional args; an options struct would be
  another exhaustive literal, strictly worse than A for the stated
  use case. Rejected.

## Open question filed as decision

Return type of `build_request`: bare `Request` (A, recommended) vs
`[Request, err]` eager validation (B). Consequential because WI-0035
(AWS SDK) compiles against the signature.

## Recommendation

Option A. Exported surface to document:

- `fn build_request(method: str, url: str, headers: []Header, body: str) -> Request`
- `fn (cl ref Client) do(req: Request) -> [Response, err]` (already present)
- `struct Header{name: str, value: str}` / `struct Request{...}` /
  `struct Response{...}` (already present)
- `fn basic_auth(user, pass) -> Header` / `fn bearer_auth(token) -> Header`
- `fn request_get(url) -> Request` / `fn request_post(url, ctype, body) -> Request` (rich defaults)
- unchanged: `get`, `post`, `new_client`, `Client.request`,
  `Client.get`, `Client.post`, `serve`, `Resp`, `Handler`.

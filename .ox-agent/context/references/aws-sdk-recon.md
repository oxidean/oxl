# AWS SDK recon — std surfaces, module layout, wire constraints (WI-0035)

Recon for issue #300 (`extra/aws`: SigV4 + query/JSON-1.0 service SDKs).
Everything below is verified against `main` as of the discovery run —
file:line refs point at the checked-in std sources.

## Module layout (ADR-0008)

- One extras module: `extra/oxl.mod` declares
  `module github.com/oxidean/oxl/extra`, versioned on `extra/v*` tags.
- Root `oxl.work` has `use ./extra` — imports of
  `github.com/oxidean/oxl/extra/<pkg>` resolve to the local tree.
- New packages are directories under `extra/` (siblings of
  `extra/gui`, `extra/testutil`); no per-package `oxl.mod`.
- Suite wiring pattern: a `tests/extra_<name>.oxl` `package main` test
  imports the module path and is exercised via
  `out=$("$TB/tests__extra_<name>$EXE")` in `tests/run.sh` — the
  `$TB/...` site is auto-collected into the prebuild batch by grep.
  A second site `( cd extra && "$TB/extra__<pkg>$EXE" )` compile-checks
  the module standalone from its own root.

## Transport seam — already on main

`std/net/http` already exposes the rich client surface (issue #127,
`std/net/http/client.oxl`):

- `struct Header { name, value }` — request/response shared, ordered.
- `struct Request { method, url, headers: []Header, body, redirects,
  decompress, proxy, http_version }` — `headers` are EXTRA headers;
  `host`, `content-length`, `connection`, `transfer-encoding`, etc.
  are client-managed and caller values are dropped
  (`managed_header`, client.oxl:437). Non-token names and CR/LF
  values are rejected (`header_value_ok`, client.oxl:464).
- `fn (cl ref Client) do(req: Request) -> [Response, err]`
  (client.oxl:1795) with `Response{status, reason, headers, body,
  ctype, chunked, trailers}` and `resp.header(name)` lookup.
- `fn new_client(tmo_ms: int) -> Client`; `Request{redirects: 0,
  decompress: false, proxy: "direct"}` gives the flat legacy behavior.
- `http.parse_url(url) -> [Url{host, port, path, secure}, err]`
  (http.oxl:384) is exported — host/port/path derivation for signing
  does not need re-parsing.

Consequence: issue #298's proposed surface is a refinement of an
existing API, not a blocker. `X-Amz-Target`/`Authorization`/`x-amz-date`
headers are all expressible through `Request.headers` today. Build the
SDK transport on `Client.do` + `Request` and keep the call site in one
internal helper so a later `build_request` shape is a one-line change.

## Crypto / encoding surfaces

- `std/crypto/hmac`: `hmac.new(sha256.new, key: []byte) -> hash.Hash`
  (write/sum/reset/blocksize — `sum(nil)` returns the 32-byte MAC).
- `std/crypto/sha256`: `sum256([]byte) -> own []byte`,
  `hexdigest([]byte) -> str`, incremental `new()`.
- `std/encoding/hex`: `encode([]byte) -> str` (lowercase — SigV4 wants
  lowercase), `decode(str) -> [own []byte, err]`.
- `std/encoding/json`: `jparse(src) -> own Json` (null-node on
  malformed), `tojson(ref Json) -> str`, `jobj/jarr/jstr/jint/jfloat/
  jbool/jnull` builders, `jadd(obj, key, val)`/`jarrb` append,
  `jget(obj, key) -> own Json` (detached copy or nil), node kinds
  0 null, 1 bool, 2 int, 3 str, 4 obj, 5 arr, 6 float.
- `std/encoding/xml`: descriptor-driven marshal/unmarshal, v1 limits —
  no namespace handling (names compare literally, prefix and all),
  unmarshal ignores unmatched elements. AWS query-protocol responses
  are xmlns-namespaced on the root; element names like `SendMessageResult`
  carry no prefix, so field-name matching works if the struct tags name
  the local element names. For error shapes only a small decode
  (`Error.Code`, `Error.Message`) plus targeted member extraction is
  needed — a minimal hand-rolled tag-text extractor may be simpler than
  full structs where responses are flat.
- `std/net/url`: `queryescape(s) -> str` (form bodies),
  `pathescape(s) -> str`, `parsequery(query) -> [own Values, err]`,
  `Values`/`vadd`/`vencode` for `application/x-www-form-urlencoded`.
  SigV4 needs its own uriEncode (unreserved `A-Z a-z 0-9 - _ . ~`,
  everything else `%XX` uppercase hex) — the url.escape mode tables
  live in std/net/url/url.oxl:84; verify per RFC 3986 rather than
  assuming parity with AWS's rule.

## Gaps to implement in-module

- **Civil time**: `std/time` exposes only `unix()`/`unix_ms()`/
  `sleep_ms`. SigV4 needs `YYYYMMDD'T'HHMMSS'Z'` (x-amz-date) and
  `YYYYMMDD` (credential scope) from unix seconds — implement a
  days-to-civil conversion in `extra/aws` (deterministic, unit-testable
  against known epochs).
- **SigV4**: canonical request (method, uri-encoded path, sorted query,
  canonical headers w/ trimmed+minified values, signed header list,
  payload hash), string-to-sign (`AWS4-HMAC-SHA256`, amzdate, scope,
  canonical-request hash), key derivation
  `HMAC("AWS4"+secret, date) -> region -> service -> "aws4_request"`,
  signature = hex(HMAC(key, string-to-sign)).
- **Credential chain**: `AWS_ACCESS_KEY_ID`/`AWS_SECRET_ACCESS_KEY`
  (+ `AWS_SESSION_TOKEN`) env vars first, then
  `~/.aws/credentials` INI (`[default]` or `AWS_PROFILE`) via
  `os.getenv`/`os.open`+`File.read`, then explicit static keys
  passed in config (documented precedence in issue).
- **Retry**: `msleep`-based backoff with jitter; `std/crypto/rand`
  exists if a non-deterministic jitter source is wanted — check its
  surface before relying on it in tests (seed control matters).
- **Error surface**: typed `AwsError` carrying `code` (e.g.
  `ResourceNotFoundException`), `message`, `status`, request id.
  Query-protocol errors decode `<Error><Code>` + `<Message>`;
  JSON 1.0 errors come as `{"__type":"...","message":"..."}`
  plus the `x-amzn-errortype` response header.

## Protocol families (issue scope)

- Query protocol (`Action=`+`Version=` form POST,
  `application/x-www-form-urlencoded`): SNS Publish/Subscribe/
  CreateTopic/ListSubscriptionsByTopic; SQS SendMessage/ReceiveMessage/
  DeleteMessage/GetQueueAttributes/CreateQueue. SQS param names use
  indexed member lists (`Attribute.N.Name`, `MessageAttribute...`) —
  get shapes right per AWS API docs.
- JSON 1.0 (`X-Amz-Target: DynamoDB_20120810.<Op>`,
  `content-type: application/x-amz-json-1.0`): DynamoDB CreateTable/
  PutItem/GetItem/UpdateItem/Query/DeleteItem + AttributeValue
  marshalling S/N/B/M/L (and NULL/BOOL for completeness where cheap)
  both directions + GSI shapes (KeySchema, AttributeDefinitions,
  GlobalSecondaryIndexes with Projection).
- REST/JSON (S3, Lambda): explicitly deferred — note in spec + PR.

## Test posture

No AWS emulator in CI. Deterministically testable: SigV4 canonical
request/string-to-sign/signature against computed vectors (AWS's
published get-vanilla-query-order-key-case suite shape, reproduced
in-code with expected outputs derived per the documented algorithm),
AttributeValue round-trips, query-protocol form bodies, X-Amz-Target
header + content-type, error-shape parsing (XML + `__type`),
credential precedence (env -> file -> static, env wins), civil-time
conversion edges (leap years, epoch 0, Y2038). Transport stays behind
a `post` seam inside the aws package so a real endpoint test can drop
in later without touching call sites.

## Related specs/decisions of record

- ADR-0008 monorepo-oxl-extra — module layout (above).
- context/standards/language-principles.md — `[v, err]` errors,
  scope arenas + explicit `own` escapes, no macros.
- context/specs/protocol-backlog-218-224.md — how prior std protocol
  work was sliced; same "unit-tested wire codec, transport seam"
  pattern applies.

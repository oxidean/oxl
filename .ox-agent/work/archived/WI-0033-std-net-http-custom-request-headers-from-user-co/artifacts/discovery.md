# WI-0033 discovery — std/net/http custom request headers (issue #298)

## What exists

- `std/net/http/client.oxl` already implements the rich request path:
  `struct Header{name, value}`, `struct Request` with `headers` plus
  `redirects`/`decompress`/`proxy`/`http_version` policy, and
  `fn (cl ref Client) do(req: Request) -> [Response, err]`.
- Dispatch validation is complete: `managed_header` rejects
  client-owned names (host, content-length, connection,
  transfer-encoding, keep-alive, upgrade, te, trailer,
  proxy-authorization, proxy-connection); `header_value_ok` enforces
  RFC 7230 token names and rejects CTLs/DEL in values. Both run inside
  `do_once_http1` and `valid_http2_request` (covering h1/h2/h3).
- oxl has no decl-level visibility — every decl is importable, so the
  issue's "package-private" means undocumented-by-convention.

## What's missing

- A documented constructor for a `Request` with caller headers and
  legacy-flat policy defaults. `request_get`/`request_post` turn the
  rich defaults ON (redirects -1, decompress true, env proxy); the
  only alternative is an exhaustive 8-field struct literal.
- Tests: `tests/httpclient_rich.oxl` already exercises `cl.do` +
  header mutation/injection negatives via a raw-listener fake server —
  the pattern to extend.

## Constraints

- std/ changes alter emitted C → `scripts/stage0.sh emit` must
  regenerate `bootstrap/stage0/oxl.c` in the same PR.
- WI-0035 (AWS SDK, parallel workstream) consumes this surface:
  DynamoDB needs `X-Amz-Target`; SigV4 needs `Authorization`,
  `x-amz-date`, `x-amz-content-sha256` — all plain `[]Header` entries.
- Keep `get`/`post`/`new_client`/`Client.request` byte-for-byte
  behavior (legacy defaults: redirects off, decompress off, direct).

## Specs of record consulted

- `context/specs/protocol-backlog-218-224.md`,
  `implement-protocol-backlog-issues-218-224.md` (cover
  `std/net/http/**`) — scoped to protocol deliveries; additive
  constructor conforms.
- `context/specs/http3-quic-client.md`,
  `http-3-client-over-quic-issue-219.md` — h3 selection in `do_once`;
  unaffected.

Full map: `context/references/http-client-surface.md`.

---
covers:
  - extra/aws/**
  - tests/extra_aws*.oxl
---
# WI-0035 spec — extra/aws service SDKs (issue #300, first cut)

Issue #300's "scope for a first cut", full implementation (no shims).
REST/JSON services (S3, Lambda) are deferred follow-up work.

## Module layout

New packages in the existing extras module (`extra/oxl.mod` declares
`github.com/oxidean/oxl/extra`; ADR-0008, ADR-0017):

    extra/aws/           package aws — shared core
    extra/aws/sns/       package sns
    extra/aws/sqs/       package sqs
    extra/aws/dynamodb/  package dynamodb
    extra/aws/README.md  usage + coverage notes
    tests/extra_aws.oxl  package main test wired into tests/run.sh

## Core contract — package aws

```oxl
struct Config {
    region: str,          // required for signing scope; "" tolerated
                          // for emulator endpoints that ignore it
    endpoint: str,        // "" = https://<service>.<region>.amazonaws.com
    access_key: str,      // explicit static credentials ("" = unset)
    secret_key: str,
    session_token: str,
    profile: str,         // shared-file profile; "" = AWS_PROFILE env
                          // then "default"
    retries: int,         // extra attempts after the first; default 3
    timeout_ms: int,      // per-attempt http.Client budget; default 30000
}
fn new_config(region: str) -> Config

struct Credentials { access_key: str, secret_key: str,
                     session_token: str, source: str }
fn resolve_credentials(cfg: ref Config) -> [Credentials, err]
```

- `resolve_credentials` precedence (ADR-0017): explicit
  `cfg.access_key`+`secret_key` → `AWS_ACCESS_KEY_ID`/
  `AWS_SECRET_ACCESS_KEY` (+`AWS_SESSION_TOKEN`) → shared credentials
  file (`AWS_SHARED_CREDENTIALS_FILE` else `~/.aws/credentials`,
  profile `cfg.profile` else `AWS_PROFILE` else `default`). Missing or
  incomplete at every step → err. Partial env pair (key without
  secret) is an err, not a fall-through.
- `new_config` supplies retries=3, timeout_ms=30000; endpoint ""
  derives `https://<service>.<region>.amazonaws.com` at call time
  (`service_endpoint(cfg, service)`).

### Signing

```oxl
// package-internal contract; service packages never call it directly
fn sign_headers(cfg: ref Config, cred: ref Credentials, service: str,
                method: str, url: str, headers: []http.Header,
                body: str, now_unix: int) -> own []http.Header
```

Implements AWS SigV4 per the public algorithm: canonical request
(HTTP method, URI-encoded path segments — unreserved
`A-Z a-z 0-9 - _ . ~` pass, `/` preserved, all else `%XX` uppercase,
query params sorted by encoded name then value, canonical headers
lowercased+trimmed+minified+sorted, signed-header list, hex sha256
payload hash), string-to-sign (`AWS4-HMAC-SHA256`, amzdate
`YYYYMMDD'T'HHMMSS'Z'`, scope `YYYYMMDD/region/service/aws4_request`,
canonical-request hex hash), key derivation
`HMAC("AWS4"+secret, date) → HMAC(region) → HMAC(service) →
HMAC("aws4_request")`, signature hex. Output headers: the input set
plus `host`, `x-amz-date`, `authorization` (+ `x-amz-security-token`
when a session token is present).

- `now_unix` is a parameter (not a `now()` read) so tests sign fixed
  vectors; callers pass `time.unix()`.
- Civil-time helpers in-module (std/time has none):
  `amz_date(unix) -> str` → `YYYYMMDD'T'HHMMSS'Z'`,
  `scope_date(unix) -> str` → `YYYYMMDD` — days-to-civil conversion,
  leap years included.

### Transport + protocols

```oxl
// the ONLY std/net/http call site — the #298 swap point (ADR-0017)
fn post(cfg: ref Config, service: str, cred: ref Credentials,
        target: str, ctype: str, body: str, extra: []http.Header)
        -> [http.Response, err]

fn query_call(cfg: ref Config, cred: ref Credentials, service: str,
              action: str, version: str, params: []Pair)
              -> [str, err]     // response body or boxed AwsError
fn json10_call(cfg: ref Config, cred: ref Credentials, service: str,
               target_prefix: str, op: str, payload: ref json.Json)
               -> [own json.Json, err]
```

- `post` builds `http.Request{method: "POST", url, headers,
  body, redirects: 0, decompress: false, proxy: "", http_version: ""}`
  → `http.new_client(cfg.timeout_ms).do(req)`. Signing happens here,
  immediately before send.
- `query_call`: form-encodes `Action`, `Version`, then each `Pair`
  via `url.queryescape` (`application/x-www-form-urlencoded`), POSTs,
  decodes XML error shapes on non-2xx (`<Error><Code>`, `<Message>`,
  `<RequestId>`).
- `json10_call`: `X-Amz-Target: <prefix>.<op>`,
  `content-type: application/x-amz-json-1.0`, body `tojson(payload)`;
  on non-2xx extracts code from `x-amzn-errortype` header else the
  JSON `__type` member (stripping any `prefix#` namespace).
- Retry in `post`: `cfg.retries` extra attempts on transport err or
  status >= 500 (and `code == "Throttling*"`), never on 4xx;
  exponential backoff `base * 2^n` (base 100ms, cap 20s) + full jitter
  `rand_ms(seed, bound)` — jitter takes a seed param so tests stay
  deterministic; production passes `now_ms()`.

### Errors

```oxl
struct AwsError { code: str, message: str, status: int,
                  request_id: str, service: str }
```

Returned as `box(AwsError{...})`; `errors.as(e, out)` recovers it;
`errors.msg` yields a `<service>: <code>: <message>`-shaped string
via a pre-formatted code path (box payload name alone isn't human
text — the message is also wrapped so the plain string is useful).

## Service contracts

### extra/aws/sns — query protocol, version 2010-03-31

```oxl
struct Client { cfg: aws.Config, cred: aws.Credentials }
fn new(cfg: aws.Config) -> [Client, err]      // resolves creds eagerly
fn (c ref Client) create_topic(name: str) -> [TopicArn, err] // str
fn (c ref Client) publish(topic_arn: str, message: str,
                          subject: str) -> [str, err] // MessageId
fn (c ref Client) subscribe(topic_arn: str, protocol: str,
                            endpoint: str) -> [str, err] // SubArn
fn (c ref Client) list_subscriptions_by_topic(topic_arn: str,
    next_token: str) -> [Subs, err]
// struct Sub { arn, owner, protocol, endpoint }
// struct Subs { subs: []Sub, next_token: str }
```

### extra/aws/sqs — query protocol, version 2012-11-05

```oxl
struct Client { cfg, cred }
fn new(cfg: aws.Config) -> [Client, err]
fn (c ref Client) create_queue(name: str,
                               attrs: []Pair) -> [str, err] // QueueUrl
fn (c ref Client) send_message(queue_url: str, body: str,
                               delay_seconds: int) -> [str, err] // MessageId
fn (c ref Client) receive_message(queue_url: str,
    max_messages: int, wait_seconds: int) -> [Msgs, err]
// struct Msg { message_id, receipt_handle, body, md5 }
fn (c ref Client) delete_message(queue_url: str,
                                 receipt_handle: str) -> err
fn (c ref Client) get_queue_attributes(queue_url: str,
    names: []str) -> [Attrs, err] // struct Attrs { names, vals } parallel
```

- SQS ops take the queue URL, not a queue name — `QueueUrl` form-
  encodes as the `QueueUrl` param while the HTTP POST still goes to the
  service endpoint per AWS's documented wire shape.
- Indexed params (`Attribute.1.Name`) are built by caller loops into
  `[]Pair`; the core never hardcodes member names.

### extra/aws/dynamodb — JSON 1.0, target prefix DynamoDB_20120810

```oxl
enum AttrV {
    S(str), N(str), B([]byte), Bool(bool), Null,
    SS([]str), NS([]str),
    M(own AttrMap), L(own AttrList),
}
struct AttrPair { key: str, val: AttrV }
struct AttrMap  { pairs: []AttrPair }     // item / M value
struct AttrList { items: []AttrV }

fn av_marshal(v: ref AttrV) -> own json.Json       // {"S":"x"} shapes
fn av_unmarshal(j: ref json.Json) -> [AttrV, err]  // both directions
fn item_to_json(m: ref AttrMap) -> own json.Json
fn item_from_json(j: ref json.Json) -> [AttrMap, err]
```

B encodes base64 via std/encoding/base64; N stays a str per AWS's
wire contract. SS/NS included (same shape family, near-free).

```oxl
struct Client { cfg, cred }
fn new(cfg: aws.Config) -> [Client, err]
fn (c ref Client) create_table(t: ref TableDef) -> err
// struct KeyElem { name: str, kind: str }        // HASH|RANGE
// struct AttrDef { name: str, ty: str }           // S|N|B
// struct Gsi { name: str, keys: []KeyElem,
//              projection: str,                  // ALL|KEYS_ONLY|INCLUDE
//              include_attrs: []str,
//              read_units: int, write_units: int }
// struct TableDef { name: str, keys: []KeyElem, attrs: []AttrDef,
//                   gsis: []Gsi, read_units: int, write_units: int }
fn (c ref Client) put_item(table: str, item: ref AttrMap) -> err
fn (c ref Client) put_item_cond(table: str, item: ref AttrMap,
    cond_expr: str, expr_names: []Pair, expr_vals: ref AttrMap)
    -> err // ConditionalCheckFailedException surfaces via errors.as
fn (c ref Client) get_item(table: str, key: ref AttrMap,
                           consistent: bool) -> [Item, err]
// struct Item { found: bool, m: AttrMap }
fn (c ref Client) delete_item(table: str, key: ref AttrMap) -> err
fn (c ref Client) update_item(table: str, key: ref AttrMap,
    update_expr: str, cond_expr: str, expr_names: []Pair,
    expr_vals: ref AttrMap) -> err
fn (c ref Client) query(table: str, key_cond: str, index: str,
    expr_names: []Pair, expr_vals: ref AttrMap,
    limit: int, scan_forward: bool) -> [Items, err]
// struct Items { items: []AttrMap, count: int,
//                last_key: AttrMap, has_more: bool }
```

- Expression names are caller-supplied `#k` → `Name` pairs (Pair is a
  generic two-str row type defined once in `aws`); values go through
  `AttrMap`.
- `Item`/`Items` return owned trees; empty `m.pairs` + `found=false`
  on GetItem miss. Query pagination is caller-driven via `has_more` +
  a follow-up `exclusive_start_key` — a `Query.exclusive_start_key`
  param on `query` carries it.

## Suite wiring (mirrors extra_testutil)

- `tests/extra_aws.oxl` (`package main`, imports all four packages
  through `github.com/oxidean/oxl/extra/...`) exercising the
  deterministic surface below; run.sh gains an `== extra aws ==`
  section with `out=$("$TB/tests__extra_aws$EXE")` plus the standalone
  `( cd extra && "$TB/extra__aws$EXE" )` compile gate for the core and
  a `for` loop over the service packages the same way (`extra__aws__sns`
  etc. — slug map: `extra/aws/sns` → `extra__aws__sns`).

## Acceptance criteria (deterministic — no emulator)

1. **SigV4**: for a fixed request + credentials + unix time, the
   canonical request, string-to-sign, and signature equal values
   computed per the documented algorithm (vectors embedded in-test;
   method mirrors AWS's published `get-vanilla-query-order-key-case`
   suite shape, cited in-test). Key derivation chain verified at each
   hop (`date → region → service → aws4_request`).
2. **Civil time**: `amz_date`/`scope_date` on epoch 0, a known
   mid-year instant, a leap-day, a Y2038-boundary second.
3. **Query protocol**: `query_call`'s encoded form body equals the
   hand-computed `Action=..&Version=..&k=v` string incl. percent-
   encoding of ` `: `+`-vs-`%20` per AWS's form contract; indexed
   params (`Attribute.1.Name`) serialize in order.
4. **JSON 1.0**: request carries `X-Amz-Target: DynamoDB_20120810.Query`
   + `application/x-amz-json-1.0` + the exact `tojson` body — asserted
   through the captured-request seam (a `post` test double).
5. **AttrV round-trip**: marshal→unmarshal equality over S/N/B/BOOL/
   NULL/SS/NS/M/L incl. nested M-in-M and base64 B bytes.
6. **Error shapes**: XML `<ErrorResponse>` → AwsError{code,message,
   request_id}; JSON `{__type: "com.amazonaws...#ConditionalCheck
   FailedException", message}` → code without the namespace prefix;
   `errors.as` recovers the boxed value; 4xx responses never retry.
7. **Credentials**: static > env > file precedence, partial env pair
   errors, profile selection, missing-everything errors.
8. **Endpoint override**: `cfg.endpoint` set → requests target it
   verbatim (host header + signing host from the override).
9. **No retries on success paths of the seam; retry counting** on a
   fake transport returns after N 500s.
10. `bash scripts/stage0.sh` clean; `tests/run.sh` green including the
    new section. No `bootstrap/` or `std/` changes → no
    `stage0.sh emit` regen needed.

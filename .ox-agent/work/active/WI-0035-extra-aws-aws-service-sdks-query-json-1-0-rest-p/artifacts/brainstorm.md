# WI-0035 brainstorm — extra/aws package shape and API surface

## The decision space

Issue #300 fixes WHAT (core + query-family SNS/SQS + JSON-1.0 DynamoDB,
typed errors, no emulator) but leaves the package topology and the
service-client call shape open.

## Option A — single flat `extra/aws` package

All core + services in one package, files per concern
(`sigv4.oxl`, `sns.oxl`, `sqs.oxl`, `dynamodb.oxl`).

- + One import; zero internal-visibility design needed (oxl exports
  every top-level fn — cross-package internals are public anyway).
- + Simplest file layout; no inter-package dependency graph.
- - The `aws.` namespace carries ~40 service-op methods; users can't
  import one service; a future REST/JSON family (S3) inflates it
  further. Diverges from every AWS SDK's service-package mental model.

## Option B — `extra/aws` core + service subpackages (RECOMMENDED)

`extra/aws` holds Config, Credentials+chain, SigV4 signer, AwsError,
civil-time, retry, and the single `post` transport seam;
`extra/aws/sns`, `extra/aws/sqs`, `extra/aws/dynamodb` are thin
per-service packages whose Client wraps the core.

- + Mirrors AWS SDK v2 (`aws` + `service/<name>`); users import what
  they use; REST/JSON services later add dirs without touching query
  clients.
- + Core protocol helpers (query_call form-encode + json10_call
  X-Amz-Target) live in `aws`, shared by the service packages —
  protocol family == code sharing, service == API grouping.
- - Cross-package internal calls are technically public (oxl has no
  pub modifier). Mitigated by the underscore-prefix convention already
  used in std (`do_once`, `read_request`) and by documenting that
  `_`-names are unversioned internals.
- ~ Two-level fanout is one import deeper than option A.

## Option C — protocol-family packages

`extra/aws/query` + `extra/aws/json10` as the shared layer, service
code inlined into them (`query.sns_publish`).

- + Protocol code sharing is maximal.
- - Wrong axis: users think in services, not wire protocols; the
  issue itself asks for "client per protocol family" as an internal
  structure, not the public grouping. Rejected — the protocol split
  lands inside `aws` as call helpers instead.

## Recommended shape (Option B)

    extra/aws/           package aws — Config, Credentials, sign,
                         aws_error, amzdate/days-to-civil, retry,
                         post() seam, query_call/json10_call,
                         uri_encode, form helpers
    extra/aws/sns/       package sns — Client{...} + ops
    extra/aws/sqs/       package sqs — Client + ops
    extra/aws/dynamodb/  package dynamodb — Client + ops + AttrV

    cfg := aws.new_config("us-east-1")              // sane defaults
    cfg.endpoint = "http://localhost:4566"          // emulator
    [cred, e] = aws.resolve_credentials(cfg)        // env -> file -> static
    cl := sns.new(cfg)                              // cfg carries creds
    [r, err] = cl.publish(topic_arn, message)

- `new_config(region)` returns a value Config (struct literals are
  exhaustive — a constructor keeps later fields non-breaking).
- `resolve_credentials` precedence: explicit cfg static keys ->
  AWS_ACCESS_KEY_ID/AWS_SECRET_ACCESS_KEY(+SESSION_TOKEN) ->
  AWS_SHARED_CREDENTIALS_FILE / ~/.aws/credentials [AWS_PROFILE|default].
  (Issue lists env first; env-over-file preserved. Static-in-config
  wins over env because it's an explicit caller choice — flagged as a
  decision point for ADR.)
- Errors: `struct AwsError{code,message,status,request_id,service}`
  returned via `box()` so `errors.as(e, out)` extracts the typed
  payload and plain `errors.msg`/`is` still work.
- Retry: `retries` count on Config, exponential backoff + jitter over
  `msleep`; transport-only (5xx + conn errors retry, 4xx never).
- Transport seam: package-private-shaped `post(cfg, url, headers, body)
  -> [http.Response, err]` — the only place `Client.do` is called, so
  issue #298's `build_request` (if it lands) swaps in one spot.

## Open questions / disagreements preserved

- Credential precedence order (static-keys vs env) — the issue lists
  "env vars, shared credentials file, explicit static keys"; whether
  explicit static config should trump env is a judgment call. ADR
  candidate; default: explicit static keys last (env wins) matching
  the issue's written order? No — explicit args in an SDK almost
  always win (aws-sdk-go: static > env). DECIDED in ADR: static >
  env > file, with the issue's order documented as the fallback chain.
- SNS/SQS response decoding: full xml.unmarshal descriptor structs vs
  a small tag-text extractor. Leaning: xml.unmarshal per-op response
  structs (it exists, descriptor lane is tested) with an internal
  block-scanner for repeated members (SQS Message lists).
- Jitter source: std/crypto/rand is non-deterministic; for testability
  the backoff computation takes an explicit jitter seed — sleep stays
  real, math stays verifiable.

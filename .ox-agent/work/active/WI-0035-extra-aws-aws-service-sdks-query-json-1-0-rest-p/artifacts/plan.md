# WI-0035 implementation plan — extra/aws service SDKs

Spec: artifacts/spec.md (covers: extra/aws/**, tests/extra_aws*.oxl).
Decisions: ADR-0019 (topology, precedence, seam), ADR-0018 (service
API shape). Stack check: `feat/wi0033-http-request-headers-298` absent
on origin at plan time — the transport seam (`http.Client.do` +
`Request.headers`, already on main) makes this non-blocking; the SDK
funnels all HTTP through one `post` helper as the recorded swap point.
Recheck the branch at implement start; rebase if it appeared.

## Stages

### Stage 1 — toolchain sanity (gate: `oxl` builds)

`bash scripts/stage0.sh` → ./target/oxl. No bootstrap/std changes
expected, so no `emit` regen. Quick smoke: compile a hello-world
import of `std/crypto/hmac` to confirm the workspace resolves.

### Stage 2 — aws core, pure halves (no transport)

Files: `extra/aws/aws.oxl`, `extra/aws/timeconv.oxl`,
`extra/aws/sigv4.oxl`, `extra/aws/urienc.oxl`, `extra/aws/creds.oxl`,
`extra/aws/errors.oxl`.

- timeconv: days-to-civil + `amz_date`/`scope_date`.
- urienc: AWS unreserved-set percent encoder (uppercase hex).
- sigv4: canonical request builder, string-to-sign, key-derivation
  chain, `sign_headers` over `[]http.Header` (imports std/net/http for
  the Header type only — no calls).
- creds: `resolve_credentials` (static → env → file INI parse).
- errors: `AwsError` + `aws_error(...) -> err` box helper + a
  formatted `message` so plain `errors.msg` stays useful.
- Config/`new_config`/`service_endpoint`/`Pair` here too.

Gate: `oxl build --test extra/aws` compiles; unit tests for all of
the above land in `tests/extra_aws.oxl` alongside (acceptance 1,2,7,8).

### Stage 3 — transport + protocol helpers

Files: `extra/aws/post.oxl` (seam + retry + jitter), `query.oxl`,
`json10.oxl`, plus a `fakepost` test hook: `post` reads a
package-level transport override `aws._transport` — set by tests to a
capture fn so service calls assert on the built Request without a
socket; production default is `http.Client.do`.

Gate: form-body encoding, X-Amz-Target header, error-shape parsing
(XML + `__type`), retry counting vs 500s — acceptance 3,4,6,9.

### Stage 4 — services

`extra/aws/sns/sns.oxl`, `extra/aws/sqs/sqs.oxl`,
`extra/aws/dynamodb/dynamodb.oxl` + `extra/aws/dynamodb/attrv.oxl`
(marshal/unmarshal, item converters).

- SNS: create_topic, publish, subscribe, list_subscriptions_by_topic.
- SQS: create_queue, send_message, receive_message, delete_message,
  get_queue_attributes — QueueUrl addressing, `Attribute.N.Name`
  indexed params, `<Message>` block scan for receive.
- DynamoDB: create_table (+GSI), put_item(+cond), get_item,
  update_item, query (pagination out-params), delete_item; AttrV nine
  variants both directions.

Gate: service ops build the right action/target/params through the
capture seam; AttrV round-trip; per-package standalone compile.

### Stage 5 — suite wiring + docs

- `tests/extra_aws.oxl` full coverage of acceptance criteria.
- `tests/run.sh`: `== extra aws ==` section — `$TB/tests__extra_aws`
  run + `( cd extra && ... )` standalone compile gates for all four
  packages (`extra__aws`, `extra__aws__sns`, `extra__aws__sqs`,
  `extra__aws__dynamodb`).
- `extra/aws/README.md`: import paths, config/credentials example,
  emulator endpoint note, deferral of REST/JSON.

Gate: `bash tests/run.sh ./target/oxl` green end-to-end.

## Dependencies

1→2→3→4→5 strictly serial (same package set, shared seam).
Stage 3's fake-transport hook is the load-bearing piece for every
later gate.

## Risks

- oxl enum payload recursion (`AttrV.M(own AttrMap)`/`L(own AttrList)`)
  is unverified — Stage 4 starts with a 20-line compile probe; fallback
  shape is `M(own AttrPairs)`-of-Pair if the direct form rejects.
- xml.unmarshal on AWS's xmlns-rooted responses may hit v1 limits —
  fallback: internal tag-block text scanner (spec already allows).
- #298 branch may appear mid-implementation → rebase, adopt any new
  builder inside `post` only.

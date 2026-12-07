# ADR-0018: extra/aws service API shape — QueueUrl addressing, AttrV breadth, expression params

Status: accepted (WI-0035) — 2026-12-07

## Decision

Service-level API choices that fall out of the WI-0035 spec:

- **SQS operations address queues by `QueueUrl`, not queue name.**
  AWS's query API models a queue as its URL (CreateQueue returns it);
  ops form-encode `QueueUrl=<url>` against the service endpoint.
  Callers keep the URL from `create_queue` rather than the SDK
  synthesizing `/<account>/<name>` paths an emulator may not honor.
- **AttrV covers S/N/B/BOOL/NULL/SS/NS/M/L.** The issue's required
  set is S/N/B/M/L; BOOL/NULL/SS/NS are the same one-key JSON shape
  family and cost nothing — omitting BOOL would make
  `ConditionCheck`-style data unrepresentable in practice. BS (binary
  set) stays out: rare and ambiguously ordered.
- **Expression params are caller-composed pairs.** DynamoDB
  `ExpressionAttributeNames` is `[]aws.Pair{#k → name}` and
  `ExpressionAttributeValues` an `AttrMap`; the SDK doesn't parse or
  rewrite expression strings. `put_item_cond`/`update_item`/`query`
  take explicit `cond`/`update`/`key_cond` expression strings.
- **Retry is transport-level only.** `post` retries connection errors
  and status >= 500 (+ throttling codes) with full-jitter exponential
  backoff; 4xx never retries. The jitter function takes a seed so the
  backoff curve is unit-testable deterministically.
- **Signing clock is injected.** `sign_headers` takes `now_unix`;
  production callers pass `time.unix()`. This is what makes the SigV4
  vectors deterministic.

## Rationale

- QueueUrl addressing matches the service's own data model and avoids
  inventing an account-id path scheme local emulators don't implement
  uniformly (Floci, LocalStack differ).
- AWS SDKs universally put explicit config above the ambient
  environment; the seed-injected jitter and clock keep the
  deterministic-test posture the spec demands without giving up real
  production behavior.
- Pair-based expression params keep the SDK honest — a half-parser
  for DynamoDB expressions would be worse than none.

## Consequences

- `sqs.send_message(qurl, body, delay)` etc. never derive URLs;
  callers pass what `create_queue` (or the console) returned.
- Adding BS/NS-style set types later is a non-breaking enum variant.
- A real-expression builder is future sugar, not core surface.

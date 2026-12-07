# WI-0035 discovery — extra/aws SDKs (issue #300)

## Scope read

Issue #300 asks for a first-party extras module set covering: shared
core (SigV4 over std/crypto, credential chain env -> shared file ->
static, endpoint override + region + retry-with-jitter config, typed
errors carrying AWS codes), a query-protocol family (SNS Publish/
Subscribe/CreateTopic/ListSubscriptionsByTopic; SQS SendMessage/
ReceiveMessage/DeleteMessage/GetQueueAttributes/CreateQueue), and a
JSON 1.0 family (DynamoDB CreateTable/PutItem/GetItem/UpdateItem/
Query/DeleteItem + AttributeValue S/N/B/M/L both directions + GSIs).
REST/JSON is explicitly later work. No emulator in CI — deterministic
unit tests only.

## Findings

1. **Transport is NOT blocked.** `std/net/http` already exports
   `Header`, `Request{headers}`, `Response`, `Client.do`, `new_client`,
   `parse_url` (issue #127 surface, `std/net/http/client.oxl`). Custom
   headers like `X-Amz-Target`, `x-amz-date`, `Authorization` are
   expressible today; issue #298 refines the surface but the seam the
   SDK needs exists. The SDK still funnels all transport through one
   internal `post` helper so #298's `build_request` shape (if it lands
   differently) is a single-point swap.
2. **Everything else needed exists in std**: hmac.new + sha256
   (SigV4), hex encode/decode, json tree (jparse/jget/tojson/builders),
   xml decode (with v1 namespace blind spot — fine: query-protocol
   member names carry no prefix), url.queryescape/Values (form
   bodies), os.getenv/File (credential chain), msleep (retry sleep).
3. **One real gap**: std/time has no civil-date conversion — SigV4's
   `x-amz-date`/`YYYYMMDD` scope need a days-to-civil converter,
   implemented and unit-tested in-module.
4. **Layout**: packages under `extra/` in the existing
   `github.com/oxidean/oxl/extra` module (ADR-0008); suite wiring via
   `tests/extra_aws.oxl` + `$TB` site + `( cd extra && $TB/extra__aws )`
   standalone build check, mirroring extra_testutil.
5. **Error surface**: typed `AwsError{code, message, status,
   request_id}` — query errors parse `<Error><Code>/<Message>`,
   JSON 1.0 errors parse `__type` + `x-amzn-errortype` header.

Full std-surface recon (with file:line refs) landed as a context
reference: `context/references/aws-sdk-recon.md`.

## Relevant context of record

- ADR-0008 (monorepo extras module + workspace resolution)
- context/standards/language-principles.md ([v,err], own/arena rules)
- No spec of record governs extra/aws — nothing to conform against yet;
  the item's own spec will become the record on promotion.

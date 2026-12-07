# ADR-0017: extra/aws — service-subpackage layout, credential precedence, transport seam

Status: accepted (WI-0035) — 2026-12-07

## Decision

The AWS SDK slice for issue #300 lands as one extras-module package set:
`extra/aws` (shared core) plus `extra/aws/sns`, `extra/aws/sqs`, and
`extra/aws/dynamodb` (per-service clients). Inside the core:

- **Credential precedence is static > env > shared-file.** An explicit
  `access_key`/`secret_key` on `aws.Config` wins over
  `AWS_ACCESS_KEY_ID`/`AWS_SECRET_ACCESS_KEY`, which win over
  `AWS_SHARED_CREDENTIALS_FILE`/`~/.aws/credentials`
  (`AWS_PROFILE` selects the profile, `default` otherwise).
  `AWS_SESSION_TOKEN` rides whichever source supplied the pair.
- **One transport seam.** The only `std/net/http` call in the SDK is a
  package-internal `post` helper over `http.Client.do` +
  `http.Request{headers}` (the issue #127 surface on `main`). Issue
  #298's proposed `build_request` refines that surface but is not a
  prerequisite — if it lands, the seam is the one place to swap.
- **Typed errors via `box()`.** Service ops return `err`; AWS-shaped
  failures box `aws.AwsError{code, message, status, request_id,
  service}` so callers extract with `errors.as(e, out)` while plain
  `errors.msg`/`is` keep working.
- **Protocol sharing lives in core, not the package axis.** Query
  protocol (form-POST `Action`/`Version`) and JSON 1.0
  (`X-Amz-Target` + `application/x-amz-json-1.0`) are internal call
  helpers in `aws`; users import services, not wire formats.
- **REST/JSON services (S3, Lambda) are deferred** — the core leaves
  room (path-style canonical URIs already handled by the signer) but
  no client ships.

## Rationale

- Service-subpackage grouping matches every AWS SDK's public mental
  model (aws-sdk-go-v2 `aws` + `service/<name>`); protocol family is an
  internal fact, not a user's axis.
- oxl has no visibility modifier — cross-package core calls are
  public regardless, so subpackages cost nothing in encapsulation;
  the std convention (underscore-prefixed internals, e.g.
  `http.do_once`) marks unversioned surface.
- Static-over-env precedence matches aws-sdk-go's chain (explicit
  config beats ambient); issue #300's listing order
  (env, file, static) is the fallback chain, not a precedence claim.
- `box()`/`errors.as` is the language's typed-error lane (R3,
  docs/semantics/errors.md) — string-matching on response bodies is
  what the issue asks to replace.
- No AWS emulator exists in CI; the seam keeps every operation
  unit-testable at the request/response codec layer and lets a real
  endpoint test drop in without touching call sites.

## Consequences

- Adding a service = a new `extra/aws/<name>` dir calling
  `aws.query_call`/`aws.json10_call`; no core changes for the two
  covered protocol families.
- When #298 lands, adopt `build_request` (or whatever ships) inside
  `aws.post` only — service packages never name `std/net/http`.
- A future REST/JSON family needs canonical-URI path handling the
  signer already implements; S3's payload-hash variants
  (unsigned-payload for streaming) are explicitly out of scope.
- The `extra/aws` API is unversioned like the rest of the extras
  module; breaking changes ride `extra/v*` tags per ADR-0008.

# WI-0033 plan — public request construction for std/net/http

Single-stage implementation (small additive surface). Gate: full test
suite green + stage0 snapshot regenerated in the same PR.

## Stage 1 — implement + cover

1. `std/net/http/client.oxl`:
   - Add `build_request(method, url, headers, body) -> Request` next
     to `request_get`/`request_post` with a doc comment stating the
     pinned policy (redirects 0, decompress false, proxy "direct",
     http_version "") and that `Client.do` performs header
     validation.
   - Refresh the `Request` doc comment to name the three
     constructors and their defaults; mark `Client.do`/`Response`/
     `Header`/`basic_auth`/`bearer_auth` as the supported client
     surface in their doc comments (comment edits only).
   - `http.oxl`: extend the package header comment and
     `Client.request` doc to point at `build_request`/`do` for
     caller headers.
2. `tests/httpclient_rich.oxl` — extend per spec test plan:
   build_request GET with `x-amz-target` + `bearer_auth` + custom
   header against `/hdrcheck` echo; POST body content-length;
   managed-name/CRLF/CTL/non-token negatives through `do`; legacy
   parity (redirects 0 delivers the 302).
3. Build: `bash scripts/stage0.sh` → `target/oxl`.
4. Test: `bash tests/run.sh ./target/oxl` (python3, sqlite3, curl
   present).
5. Re-emit: `scripts/stage0.sh emit` (OXL=./target/oxl) →
   `bootstrap/stage0/oxl.c` regenerated; re-run suite if emit
   changes the snapshot materially (gen1/gen2 fixpoint guards).

## Dependencies / risks

- `scripts/stage0.sh emit` needs an installed `oxl` OR accepts
  `OXL=` override — use the freshly built `./target/oxl`.
- No risk to legacy paths: constructor is additive; zero changes to
  existing function bodies.
- Parallel workstream WI-0035 depends on the exact signature —
  do not rename/retype after merge of this plan (ADR-0017).

## Commit shape

- `feat(std/net/http): public build_request for caller-supplied headers`
  covering client.oxl, http.oxl comments, test, stage0 emit,
  .ox-agent work/state files.

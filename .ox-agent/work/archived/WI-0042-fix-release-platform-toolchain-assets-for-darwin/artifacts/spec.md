# WI-0042 spec — platform toolchain assets (#329)

## Problem

`install.sh` resolves every release to `oxl-toolchain-<os>-<arch>.tar.gz`
via `asset_os_arch`, but `release.yml`'s `release` job only ever builds
and uploads `oxl-toolchain-linux-x86_64.tar.gz`. On darwin-arm64 (and
every other non-linux-x86_64 platform) the shim's fetch dies 404 —
`oxl: no toolchain asset for darwin-arm64 at v0.33.4`. The graceful
die exists and fires, but the asset it asks for can never exist.

## Scope

`release.yml` gains a `toolchain_assets` matrix job that builds,
self-gates, packages, and uploads the missing toolchain assets:

- `macos-latest` → `oxl-toolchain-darwin-arm64.tar.gz`
- `macos-15-intel` → `oxl-toolchain-darwin-x86_64.tar.gz`
  (macos-13 retired 2025-12; macos-15-intel is the Intel runner)
- `windows-latest` → `oxl-toolchain-windows-x86_64.tar.gz`
- `ubuntu-24.04-arm` → `oxl-toolchain-linux-arm64.tar.gz`

Each leg (`needs: [version, release]`, gated on `do_tool`):

1. checkout at `needs.version.outputs.sha` (the tagged commit)
2. platform deps — Windows gets the sqlite amalgamation +
   `LANG_CC=gcc`/`LANG_SQLITE_SRC` exactly as ci.yml's windows leg
   (the driver consumes `LANG_SQLITE_SRC`)
3. `scripts/stage0.sh` → seed `target/oxl`
4. gen1 `oxl-self` + gen2 `oxl-self2` builds and the driver-C fixpoint
   diff — the same self-consistency gate run.sh opens with; this is
   the per-platform proof the shipped binary is the real product
   driver, not a broken emit
5. smoke: packaged `oxl version` reports `RELEASE` tag content
6. package `oxl-toolchain/` identically to the linux leg (driver as
   `oxl` — extensionless so the shim's `exe_for` path execs it under
   git-bash — plus `std/`, `examples/`, `runtime/{rt.c,rt.h}`,
   `LICENSE`, `RELEASE`, toolchain `README.md`)
7. `gh release upload` the tarball + `.sha256` onto the release the
   `release` job created

The existing `release` job is unchanged — it keeps the suite gate,
the linux-x86_64 asset, tag creation, and release creation. Assets
upload after the release object exists.

## Contracts

- Asset filenames are exactly `oxl-toolchain-<suf>.tar.gz` +
  `.tar.gz.sha256` for every `suf` above — `asset_os_arch` in
  install.sh is the arbiter.
- The shipped binary is always named `oxl` inside the tarball
  (Windows ships `target/oxl-self.exe` content under that name —
  extensionless PE execs fine via the shim's sh entrypoint).
- `sha256sum` on Linux legs, `shasum -a 256` on macOS legs.
- No change to install.sh / the shim: names already align, and its
  graceful die stays the answer for pre-fix tags.
- Upload uses `gh release upload` with job `permissions:
  contents: write`, never softprops (the release already exists).

## Acceptance

- Workflow YAML parses; `actionlint` clean if available.
- Every `asset_os_arch`-nameable triple a CI-covered platform produces
  has a producing leg: linux-x86_64 (existing), linux-arm64,
  darwin-arm64, darwin-x86_64, windows-x86_64.
- A failed platform leg fails the workflow loudly but cannot corrupt
  the release: uploads are additive, tag/gate already landed.
- Old tags keep dying gracefully in the shim (no asset, clear error).

## Non-goals

- `windows-arm64` (windows-11-arm): no user ask, no CI coverage —
  the matrix extends mechanically when one appears.
- Backfilling assets onto already-published releases.
- install.sh platform detection changes.
- Running the full test suite per asset leg — PR CI already gates the
  tagged commit on all three OSes; the fixpoint gate proves the
  platform-built driver specifically.

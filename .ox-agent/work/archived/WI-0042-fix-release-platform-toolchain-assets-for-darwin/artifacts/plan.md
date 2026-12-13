# WI-0042 plan — platform toolchain assets (#329)

Single stage — one bounded change to `.github/workflows/release.yml`.

1. Add `toolchain_assets` job: `needs: [version, release]`,
   `if: needs.version.outputs.do_tool == 'true'`, matrix over
   {macos-latest, macos-13, ubuntu-24.04-arm, windows-latest} with a
   per-leg `suf` (darwin-arm64, darwin-x86_64, linux-arm64,
   windows-x86_64) and `permissions: contents: write`.
2. Steps per leg: checkout @ sha → platform deps (windows sqlite
   amalgamation + env, copied from ci.yml) → stage0 → gen1/gen2 build
   + fixpoint diff → package → sha256 → `gh release upload`.
3. Extract the packaging recipe once (it mirrors the release job's
   inline block; keep inline, yml has no fn abstraction).
4. Verify: `actionlint`/yaml parse; simulate `asset_os_arch` per OS;
   dry-review upload ordering vs release creation.
5. Commit `fix(release): ship darwin/windows/linux-arm toolchain assets (#329)`.

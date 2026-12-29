# WI-0048 discovery — native backend phase 5: release matrix + packaging

## Scope (from WI-0043 milestone spec, phases §5)

- 6-archive release matrix (linux-x64, linux-arm64, macos-arm64,
  macos-x64?, windows-x64, windows-arm64 — per milestone targets)
- Per-target runtime archives (`liboxlrt.a` via stage0.sh target
  param — lands in ph3, extended here)
- SHA256SUMS, PKGBUILD + Homebrew + WinGet manifests
- Acceptance: tagged release attaches all artifacts; clean-machine
  install of linux-x64 archive builds hello-world with NO cc

## Dependency

Hard-gated on WI-0046 (ph3) AND WI-0047 (ph4) — the matrix can't
exist before all targets emit. This WI is last in the phase
chain; its discovery is mostly inventory of the release pipeline
that already exists for the C lane.

## Existing surface to extend

- `.github/workflows/release.yml` — auto-release on merge,
  toolchain_assets matrix (macos-latest/darwin-arm64,
  ubuntu-24.04-arm/linux-arm64, macos-15-intel/darwin-x86_64,
  windows-latest/windows-x86_64 legs already produce assets),
  docs bundle, editors vsix, extra lane
- `scripts/release-version.sh` — tag computation
- Existing artifacts: toolchain binaries + runtime archives per
  target — ph5 adds native-lane binaries/archives to the matrix
- deb/rpm explicitly OUT (follow-up issue); DWARF/PDB = phase 6
  follow-up WI

## Notes for later stages

- "no cc installed" acceptance needs a scratch container/VM
  verification step — plan should pick the mechanism (docker
  ubuntu:24.04 + extracted archive is the cheap path).
- WinGet/Homebrew/PKGBUILD manifests are manifest-only unless
  publish credentials exist — spec should decide manifest-gen vs
  actual publish.

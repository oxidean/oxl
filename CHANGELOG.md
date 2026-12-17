# Changelog

All notable changes to oxl are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project
adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

Everything since v0.2.0: the module and package system, the bulk of
the standard library, native and LLVM codegen lanes, and the
networking/crypto stack.

### Added

- **Toolchain**: the Rust seed compiler is gone — `bootstrap/stage0/oxl.c`
  is a checked-in C snapshot of the driver, rebuilt by `scripts/stage0.sh`
  with only a C compiler; CI and releases bootstrap from it
- **LSP**: `oxl lsp` now speaks `std/encoding/json` on the wire and covers
  completion, signature help, document symbols, document highlight,
  references, rename (with shadow/capture rejection), whole-document
  formatting, semantic tokens, `workspace/didChangeWatchedFiles`, and
  `workspaceFolders` (first folder honored)
- **Editor assets**: TextMate grammar (`editors/grammars/`), VS Code
  extension skeleton (`editors/vscode/`), and setup docs
  (`docs/editors.md`)
- **Packages**: `package` clauses and directory packages; import paths
  resolve to directories and the bound name is the declared package name
- **Modules**: `oxl.mod` manifests (`module`/`oxl`/`require`/`replace`),
  root discovery, `internal/` visibility rule, import-cycle diagnostics
- **Unused imports are compile errors**, reported per file
- **Versioning**: semver requirements, pseudo-versions for commits, `/vN`
  module-path suffixes, and MVS (minimal version selection) build lists
- **Module cache**: content-addressed `~/.oxl/mod`, `oxl get` fetching
  over git, and `oxl.sum` integrity hashes verified on load
- **`oxl mod` commands**: `init`, `tidy`, `verify`, `list -m`
- **`std` module tree**: packages on their canonical paths —
  `encoding/json`, `net/http`, `net`, `path`, `path/filepath`,
  `strings`, `io`, `errors`, `strconv`, `bytes`, `bufio`, `fmt`, `os`,
  `time`, `sync`, `testing`, `sort`, `slices`, `maps`, `cmp`, `math`,
  `math/rand`, `unicode/utf8`, `flag`, `log`, `encoding/base64`,
  `encoding/hex`, `encoding/csv`, `encoding/binary`, `hash`, `crypto/md5`,
  `crypto/sha256`, `crypto/hmac`, `regexp`, `container/heap`,
  `container/list`, `container/ring`
- **`byte` / `[]byte`**: a distinct `u8` type with char-literal sugar and
  `as` conversions
- **`err` messages**: interned message registry so errors carry text —
  `errors.new(msg)`, `errors.msg(e)`, `errors.code(e)`
- **Dead-code elimination**: call-graph reachability pruning in both code
  generators, plus section GC and `OXL_*` feature gates so unused runtime
  machinery (sockets, sqlite, GUI, math) drops out of binaries
- **Windows support**: platform veneer, sockets, and a CI leg
- **Self-hosted codegen**: interface values and generic instantiations
- **Native codegen**: an LLVM lane (`--target llvm`, `--emit-llvm`,
  IR-fixpoint parity with the C lane) and a native backend — LIR +
  linear-scan allocator, x86_64 + ELF end-to-end with suspending
  frames; AArch64/Mach-O and COFF/PE phases are staged
- **Networking**: TLS 1.3 client (record layer + x509 verify), `https`,
  HTTP/2 client flow control, the protocol backlog (WebSocket, gRPC,
  mTLS, CONNECT, TLS 1.2), QUIC transport + HTTP/3 + QPACK,
  AF_UNIX sockets, and UDP datagrams
- **`std/crypto`**: AES, AES-GCM, ChaCha20-Poly1305, SHA-512, HKDF,
  RSA verify, X25519, NIST P-256/P-384, Ed25519, and bignum
- **`std/sql` + `database` sql-lite**: driver registry with
  heterogeneous `scan[T]`
- **`encoding/gob`, `encoding/xml`, `text/template`**: descriptor-driven
  marshal/unmarshal and templating
- **`std/reflect`**: runtime type descriptors + reflection intrinsics,
  surfaced through `fmt` `%v` verbs
- **Typed error payloads**: `errors.box` / `errors.as`
- **`image`**: bounded PNG, BMP, GIF, baseline JPEG, and static WebP
  decoders
- **`regexp`**: RFC 9485 Unicode category escapes (`\p{...}`)
- **`std/os` surfaces**: `environ`, `stat`, `abspath`, `term`/`signal`
  packages, and clipboard
- **`extra/aws`**: AWS SDKs — SigV4 core plus SNS, SQS (short poll),
  and DynamoDB table ops
- **Editor distribution**: versioned VS Code `.vsix`, Neovim plugin,
  installer, the `@oxidean/shiki-oxl` grammar package, and `oxlmod`
  syntax
- **Benchmarks**: cross-language perf harness — core-8 corpus, driver,
  CI leg, and a committed baseline
- **`oxl test`**: `--only-tests` and `--emit-only` flags

### Changed

- **Native lane is the default** for `oxl build`/`run`/`test`
- **Performance**: runtime `rt_strcat` capacity amortization, checker
  SalIAS edge-cell freelist recycling, bounded `fmt` working set, and
  a memory-bounded test driver (per-package scopes, streamed emit)

### Fixed

- Native-lane correctness: nil aggregate/`new()` box initialization,
  bound-value shadowing of susp/type decls in call position
- Checker: loop fixpoint convergence on rebound call results;
  package-dir clause check resolves against the canonical path
- Runtime: own-slice backing frees, susp-call child-frame retention
  until scope drain, drain-time defer orphan scopes, strcat cap-grant
  lifetime vs mid-scope frees, atomic allocation stats
- `net/http`: `Handler.route` marked susp so handlers may suspend on
  network I/O
- `image`: VP8/WebP decoder edge cases (mode order, DC residual,
  color-cache hash)
- Release/CI pipeline: manifest downgrade suppression, bump-PR polling
  bounds, macOS leg retry/timeout resilience

## [0.2.0] - 2026-11-05

The v0.2 language: the full forward spec, a self-hosted compiler, and
pilots exercising every subsystem.

### Added

- **Concurrency**: suspending functions lower to a state-machine
  transform so `spawn`ed tasks suspend without OS threads; `select` with
  timeout and default arms; buffered channels
- **Types and flow**: sum enums and `match`, slices (`[]T`, `own []T`),
  maps, `float`, first-class function values and closures, `defer`,
  methods on any named type, interfaces, generics with monomorphization,
  dotted interface constraints (`T cmp.Ordered`)
- **Ownership**: compile-time move tracking on top of the dynamic
  borrow checks — use-after-move is now a diagnostic, not a trap
- **Toolchain**: single `oxl` binary — `build`, `run`, `test`, `fmt`,
  `doc`, `lsp`; C emission through the system `cc`
- **Self-hosting**: lexer, parser, checker, and code generator written in
  oxl under `bootstrap/`; the self-compiled chain emits byte-identical
  output for checker and code generator
- **Standard library** (v0.2 core): `strings`, `json`, `os`, `http`,
  `sync`, `testing`, `time`, `collections`
- **Pilots**: HTTP CRUD service on SQLite, GUI todo app (GTK4), CLI tools

### Fixed

- Review-loop hardening across the runtime (trapped-frame teardown,
  select lock ordering, cancel races) and checker (diagnostic parity
  corpus — 39 fixtures diffed line-for-line between the seed and
  self-hosted checkers)

## [0.0.1] - 2026-11-04

First tagged state: the v0.1 language foundation.

### Added

- Core language: `fn`/`struct`/`extern`, `let`, `if`/`for`,
  `int`/`bool`/`str`/`cstr`/`err`/`chan` plus user structs
- Ownership: `own T`/`ref T`/`mut T` handles with runtime borrow checks
- Errors: `[v, err]` result returns — a dropped error is a compile error
- Concurrency: `scope`/`spawn`/`go` + `spawnBlocking` structured
  concurrency on worker and blocking pools; channels
- `extern fn` C FFI as the interop boundary
- Lexer and parser producing a full AST; the `oxl` driver binary emits C
  through the system `cc`; runtime arena allocator
- Initial standard library (`strings`, `json`, `os`, `http`, `sync`,
  `testing`, `time`, `collections`) and `examples/` corpus
- Test harness (`tests/run.sh`) and CI on Linux and macOS

[Unreleased]: https://github.com/oxidean/oxl/compare/v0.2.0...HEAD
[0.2.0]: https://github.com/oxidean/oxl/compare/v0.0.1...v0.2.0
[0.0.1]: https://github.com/oxidean/oxl/releases/tag/v0.0.1

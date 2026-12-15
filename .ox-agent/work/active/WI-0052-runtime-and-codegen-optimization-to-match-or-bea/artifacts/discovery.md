# WI-0052 — Discovery: runtime + codegen optimization vs go/rust

## Goal

Close the gap WI-0051's baseline exposes: match or beat go and rust on the
benchmark corpus — runtime speed first, memory second, across supported
platforms.

## Already-evidenced hotspots (from this session's work)

- `runtime/rt.c:2684` `rt_strcat` — re-copies the prefix per concat; the same
  quadratic class is flagged in-file at `rt.c:4956`. String-heavy corpus
  entries will expose it immediately. Fix shape: rope/buffer accumulation or
  amortized append with capacity, matching what fmt.oxl's `FBuf` already does
  at the language level.
- Scope-model retention (#373): non-own callee temps accumulate in the
  caller's arena until fn return — long-lived loops grow unboundedly
  (measured ~19GB on `fmt --check` corpus before the `scope {}` wrap).
  Resolution depends on **WI-0050 / IN-0023** (implicit per-iteration scope vs
  opt-in `scope {}` vs hybrid) — Jesse's call, options posted on #373.
- Own-alloc leaks: `RtSlice.base` machinery shipped in #374 enables freeing
  resliced own buffers — the driver/stdlib still leak `own` values by
  convention (compiler emits ~10M own allocs/emit). Worth a destructor-call
  audit pass.
- Native regalloc/codegen: linear-scan allocator, no inlining, no bounds-check
  elision — expected gap vs `-O2`-compiled C lane on hot loops. Itemize only
  after baseline shows where it matters.
- C lane: `-O2` default already (OXL_CC_OPT knob, WI-0027); emit-time
  micro-decisions (temp materialization, redundant movs) are the lever.

## Work streams (ordered)

1. **Wait for WI-0051 baseline** — optimize what the table says, not guesses.
2. **Runtime (rt.c)**: strcat class, slice push growth policy, allocator
   block sizing, hot-path memcpy/memmove usage.
3. **Memory model**: implement IN-0023's decision; own-destructor audit.
4. **Codegen quality**: whichever lane the baseline flags — redundant moves,
   compare+branch fusion, bounds-check elision where provable, leaf-call
   shrink-wrapping, small-fn inlining in the native lane.
5. **Per-platform**: x86_64 first; arm64 micro-opts ride WI-0046's encoder.

## Acceptance

- Corpus geomean ≥ 1.0× go; stretch ≥ 1.0× rust.
- Per-benchmark floor ≥ 0.8× go (no pathological regression left standing).
- Peak RSS parity or better on alloc benchmarks vs go (rust is the harder bar).
- `tests/run.sh` green; perf floors encoded as the `bench` CI gate.

## Dependencies

- Needs: WI-0051 baseline, WI-0050/IN-0023 decision (memory stream),
  WI-0046 (arm64 coverage for "all platforms").
- Independent of: WI-0047/0048.

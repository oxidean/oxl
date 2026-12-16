# WI-0052 brainstorm — optimization pass vs go/rust

Discovery: `artifacts/discovery.md`. Baseline: WI-0051's
`artifacts/baseline.md` (the numbers below are real, not guessed).
Bar (per #386): geomean ≥ 1.0× go, per-bench floor ≥ 0.8× go,
stretch ≥ rust.

## Fork 1 — the `rt_strcat` class (concat 870ms+2GB / lines 2.6s+6.2GB)

`OxlStr{ptr,n}` is flat + immutable; `rt_strcat` allocates
`a.n+b.n+1` in the scope arena and copies both. Two quadratics
compound: O(n²) copies AND O(n²) retained arena bytes (bump-arena
never frees until scope leave — the 6.2GB is retained dead
prefixes, not live data).

- **A. Change `OxlStr` repr to `{ptr,len,cap}`** — correct fix,
  rejected: every str field/param/ABI boundary triples; the
  surface is the whole language.
- **B. Chain-fusion (`a+b+c` → one `rt_strcatn`)** — removes the
  intra-statement factor only; the loop-carried `s = s + x`
  remains O(n²). Insufficient alone.
- **C. Capacity side-table amortization (recommended).**
  `rt_strcat(a,b)` looks up `a.p` in a global ptr→capacity map:
  hit + spare room → `memcpy` b at `a.p+a.n`, return
  `{a.p, a.n+b.n}` (same ptr, new len — the assignment writes the
  len back to the caller's variable); miss/full → today's
  fresh-alloc path (+ register the result with spare capacity
  when it came from this path). **Alias safety is structural:**
  aliases hold `{ptr, old_len}` and still see the old prefix —
  appends only write past `old_len`, so immutable-string
  semantics are preserved even with sharing. The sqlite_query
  site (rt.c:4956) already demonstrates the target pattern.
  - Lifetime hazard recorded: a freed scope's arena address can be
    recycled by a later arena → stale table entry would alias an
    unrelated buffer. Entries must be scope-lifetime-bound (per-
    scope registry walked at join_scope, or entries registered as
    scope-heap blocks whose teardown clears them) — fail-closed
    rule: when in doubt, no in-place append.
- **D. Rope/chunked repr** — rejected for the same ABI reason as
  A, plus every reader must learn the repr.

Expected effect: concat/lines go quadratic → amortized;
retention ~2× final size instead of O(n²). Combined with
WI-0050's iteration scoping, both benches should land near or
below go's numbers (rust's 0.72ms needs measured amortization —
the stretch).

## Fork 2 — native `loops` regression (7.5ms vs oxl-C 1.45ms)

The native lane is *slower* than the C lane on pure ALU — the
single most surprising baseline read. Hypotheses, cheapest-first:
per-index bounds checks on every slice access; no induction-var
strength reduction; spilled loop-carried values vs register
residency; redundant `itof`/cvtsi per iteration. **Approach:
profile-first** — disassemble both lanes' hot loop for the same
bench and compare op counts before touching the allocator.
A stage that tunes without this measurement is guessing.

## Fork 3 — scheduler round-trip (chanping 891ms vs go 4.8ms)

~45µs/rendezvous vs go ~0.24µs. Suspects: futex/cv wake latency
on the park→wake→steal path, worker wakeup batching, or a mutex
held across the handoff. rust mpsc is ALSO slow here (768ms —
unbounded+locked) so go's chan is the real bar. Profile-first
again: `perf stat`/`strace -c` the wake path; a spin-poll window
on parked workers is a candidate cheap fix.

## Fork 4 — mapops ~2.5× (96–108ms vs go 39 / rust 49)

`std/collections.Map` over str keys: suspects = hash function
quality (FNV vs go's runtime-maphash/memhash), bucket growth
policy (16→32768 doubling realloc copies), and per-op allocation.
Cheap wins exist independent of a swiss-table rewrite: wyhash or
FNV-1a-64 + load-factor policy + fewer allocs per op. Profile
which phase dominates (set vs get vs del) first.

## Fork 5 — sequencing the streams

- **P1 `rt_strcat` + retention** — biggest absolute gap and a
  correctness-adjacent RSS story; both fixes compound (amortized
  append halves what scoping must reclaim).
- **P2 native codegen quality** — loops regression + fib call
  overhead (native 11.9 vs go 8.5 / rust 4.3).
- **P3 scheduler** — chanping; bounded by WI-0049's susp work
  surface (park/wake machinery shared).
- **P4 map** — independent, isolated.
- Memory-model piece is WI-0050's — consumed, not duplicated.

## Disagreements kept

- Whether floors should land in THIS WI or after the re-baseline:
  spec defers floor-setting to the post-fix table (floors set
  against achieved numbers + runner variance, not aspiration).
- `perf`-style cycle counting for CI gates was dropped (variance
  too high on shared runners) — wall-median stays the gate number.

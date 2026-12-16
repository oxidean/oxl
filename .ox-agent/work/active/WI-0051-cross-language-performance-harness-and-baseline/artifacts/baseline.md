# Baseline — WI-0051 core-8 (WSL x86_64, 2026-12-15)

Methodology per ADR-0036: median of 5 timed runs (first dropped
as warmup), min reported alongside; peak RSS via per-child
`wait4` rusage; cold+warm build times; **byte-equal stdout gate
passed on every measured lane** before timing. Toolchains: oxl dev
(language 0.3), go1.26.5-X:nodwarf5 linux/amd64, rustc
1.100.0-nightly (787af2b8c).

Results record: `bench/results/20261215-223212.json`.

| bench | lane | build cold | build warm | run median | run min | rss kB | size B |
|---|---|---|---|---|---|---|---|
| fib | oxl-c | 817.8 | 824.6 | 14.60 | 14.38 | 16044 | 26904 |
| fib | oxl-native | 37.0 | 34.7 | 11.92 | 11.86 | 16044 | 103720 |
| fib | go | 2088.3 | 50.6 | 8.45 | 7.96 | 16044 | 2467817 |
| fib | rust | 114.7 | 112.7 | 4.27 | 4.21 | 16044 | 4524024 |
| loops | oxl-c | 812.3 | 810.2 | 1.45 | 1.42 | 16044 | 22776 |
| loops | oxl-native | 34.5 | 34.0 | 7.50 | 7.41 | 16044 | 103696 |
| loops | go | 1924.7 | 50.1 | 2.34 | 2.27 | 16044 | 2468464 |
| loops | rust | 111.1 | 110.5 | 1.54 | 1.48 | 16044 | 4524048 |
| slicechurn | oxl-c | 814.4 | 817.4 | 10.12 | 9.52 | 16044 | 27000 |
| slicechurn | oxl-native | skip: `unsupported builtin 'push'` | — | — | — | — | — |
| slicechurn | go | 1936.4 | 50.6 | 9.39 | 9.31 | 18512 | 2468208 |
| slicechurn | rust | 124.5 | 122.2 | 2.19 | 1.84 | 16044 | 4525216 |
| mapops | oxl-c | 846.7 | 852.7 | 96.10 | 91.45 | 76908 | 31960 |
| mapops | oxl-native | 39.0 | 38.2 | 108.16 | 105.94 | 77468 | 108312 |
| mapops | go | 1948.9 | 50.2 | 39.00 | 37.88 | 16212 | 2479367 |
| mapops | rust | 196.7 | 195.9 | 49.45 | 42.83 | 18364 | 4550456 |
| concat | oxl-c | 809.9 | 802.4 | 872.02 | 841.13 | 2013032 | 26936 |
| concat | oxl-native | 34.0 | 36.1 | 863.84 | 839.99 | 2013592 | 103696 |
| concat | go | 1948.8 | 50.6 | 191.62 | 178.45 | 16044 | 2468072 |
| concat | rust | 129.9 | 128.4 | 0.72 | 0.70 | 16044 | 4525784 |
| lines | oxl-c | 836.1 | 819.9 | 2610.51 | 2544.26 | 6172520 | 27104 |
| lines | oxl-native | skip: `unsupported builtin 'substr'` (via strings.startswith) | — | — | — | — | — |
| lines | go | 1950.1 | 49.9 | 2.43 | 1.95 | 16044 | 2480563 |
| lines | rust | 149.2 | 149.3 | 0.94 | 0.87 | 16044 | 4526136 |
| chanping | oxl-c | 854.6 | 853.7 | 890.74 | 889.17 | 16044 | 31832 |
| chanping | oxl-native | skip: `fork-6 carve — susp op not encodable yet` | — | — | — | — | — |
| chanping | go | 1973.8 | 50.8 | 4.79 | 4.65 | 16044 | 2472606 |
| chanping | rust | 252.1 | 249.5 | 768.12 | 692.25 | 16044 | 4623120 |
| hello | oxl-c | 841.8 | 825.2 | 0.31 | 0.30 | 16044 | 22512 |
| hello | oxl-native | 34.8 | 34.4 | 0.37 | 0.36 | 16044 | 103696 |
| hello | go | 1957.7 | 50.7 | 1.20 | 1.17 | 16044 | 2458947 |
| hello | rust | 106.1 | 107.1 | 0.45 | 0.43 | 16044 | 4523240 |

## Reads (WI-0052 targets, in gap order)

1. **Retention class** — `lines` 6.2GB and `concat` 2.0GB peak RSS
   vs 16MB elsewhere: arena retention until fn return (#373 class,
   WI-0050's implicit scoping is the fix) plus the `rt_strcat`
   quadratic in the loops themselves (rt.c:2684 — oxl `s +=`
   re-copies the whole string; go's `+=` is also O(n²) in theory
   but ~4.5× cheaper constant; rust `push_str` amortizes properly).
2. **chanping scheduler** — 891ms vs go's 4.8ms for 20k
   rendezvous: ~45µs/round-trip vs go's ~0.24µs. Rust mpsc is
   *also* slow here (768ms — unbounded+locked); the gap to go is
   the work-stealing executor cost.
3. **mapops** — 96–108ms vs go 39 / rust 49: ~2.5× hashing+bucket
   cost in `std/collections`.
4. **native `loops` regression** — native 7.5ms is *slower* than
   oxl-C's 1.45ms on pure ALU (bounds-check emission, regalloc
   pressure, or missed LICM — profile before assuming).
5. **fib** — native 11.9ms vs go 8.5 / rust 4.3: call-frame +
   recursion overhead; oxl-c lands between.
6. **Native build is structural** — ~35ms vs go-cold 1950ms,
   go-warm 50ms, rust ~110–250ms. The WI-0053 default-dev-lane
   argument is already made by this table.
7. **hello** — oxl-c startup 0.31ms beats everyone (22KB binary,
   thin runtime init); native binary is 4× larger (static rt) but
   still sub-ms.

# ADR-0037: `rt_strcat` amortization via a capacity side-table — `OxlStr` ABI unchanged

Status: accepted (WI-0052) — 2026-12-15

## Decision

`rt_strcat(a, b)` gains capacity amortization **inside the
runtime**, without changing the `OxlStr{ptr,n}` representation:
a `ptr → capacity` side-table records buffers with spare room;
on a hit with space for `b`, the bytes are memcpy'd at
`a.p + a.n` and `{a.p, a.n + b.n}` is returned. Miss or full →
the existing fresh-alloc path (which then registers the result
with headroom so the *next* append amortizes).

Why this shape over the alternatives:

- **Alias safety is structural, not analyzed.** An alias holds
  `{ptr, old_len}` and continues to see exactly the old prefix —
  in-place appends only ever write past `old_len`. Immutable-str
  semantics hold even when the string is shared. No escape
  analysis needed to keep correctness.
- **The ABI stays flat.** `{ptr,len,cap}` reprs and rope/chunked
  forms triple the field surface and teach every str consumer a
  new layout — rejected (brainstorm forks A/D).
- **Chain-fusion (`rt_strcatn`)** removes only the
  intra-statement factor; the loop-carried `s = s + x` quadratic
  is the one that costs 6.2GB RSS on the `lines` bench.

## Binding constraint — scope lifetime

Bump-arena addresses are recycled by later scopes: a stale
ptr→cap entry can alias an unrelated fresh buffer and corrupt it.
Table entries are therefore **scope-lifetime-bound**: each
registered buffer is tracked by its owning scope (registry walk
at `join_scope`, or registration as scope-heap blocks whose
teardown clears them). Fail-closed: when the owning scope can't
be established, the in-place path is skipped.

## Consequences

- `concat`/`lines`-class loops go from O(n²) copies **and** O(n²)
  retained bytes to amortized appends and ~2× final-size
  retention — before WI-0050's iteration scoping is even
  consulted.
- Baseline prediction to verify at re-baseline: concat ~870ms →
  low-ms (go 192ms / rust 0.72ms are the reference marks), RSS
  2GB → ~final-size×2.
- The mechanism generalizes: the same side-table can amortize
  `push`-class slice growth later (`RtSlice.base` already shipped
  the analogous machinery for reslice-correctness in #374).
- Known cost: one table lookup + occasional mutex per strcat —
  bounded and trivially cheaper than the copy it replaces.

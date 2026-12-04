# WI-0024 spec — regexp: RFC 9485 Unicode category escapes (issue #233)

## Scope

`std/regexp` accepts `\p{Name}` / `\P{Name}` Unicode general-category
escapes, positive and complemented, both standalone (atom position)
and inside `[...]` character classes. Brace-less `\pL` stays an
error (RFC 9485 requires the braced form; the existing compile-error
test pins it).

## Grammar subset

Category names are the single-letter majors plus two-letter
subcategories from RFC 9485 / XSD Part 2:

- `L`: `L` (all letters), `Ll`, `Lm`, `Lo`, `Lt`, `Lu`
- `M`: `M`, `Mc`, `Me`, `Mn`
- `N`: `N`, `Nd`, `Nl`, `No`
- `P`: `P`, `Pc`, `Pd`, `Pe`, `Pf`, `Pi`, `Po`, `Ps`
- `Z`: `Z`, `Zl`, `Zp`, `Zs`
- `S`: `S`, `Sc`, `Sk`, `Sm`, `So`
- `C`: `C`, `Cc`, `Cf`, `Cn`, `Co`

No other property names: no `Cs` (surrogates are in `C` only, for Go
parity — Go's `unicode.Categories["C"]` includes the Cs range), no
scripts (`\p{Greek}`), no brace-less `\pL`. Anything else is a
compile error (`invalid character class`).

## Table generation

`scripts/gen_unicode_categories.py` (python3, uses `unicodedata`)
emits `std/regexp/unicode_tables.oxl`:

- One sorted, disjoint `[lo,hi]` interval table per accepted name —
  rune-interval lists, not per-codepoint bitmaps.
- Majors are emitted as their own merged interval lists (smaller
  than concatenating subcategory tables).
- `ucat_ranges(name, r)` dispatches into a `Ranges`; `ucat_neg`
  materializes the complement over `[0, 0x10FFFF]` so `\P{...}`
  merges into class unions exactly like `\D`-style negated escapes.
- Header records the Unicode version (16.0.0 via python 3.14
  `unicodedata.unidata_version`) and the regen command. The emitted
  file is committed and fmt-canonical.

## Matching

Category membership lowers to the existing `Cls` range-union path —
`\p{...}` parses to an `N_CLS` atom, inside brackets it merges into
the class union. `Cls` intervals are normalized (sorted + merged) at
registration so `incls` binary-searches; semantics unchanged, just
O(log n) membership for large tables like `\p{L}` (~670 intervals).

`[^\p{L}]` = complement of the union (Cls.neg), `[\P{L}x]` = union
of complemented ranges with `x` — same algebra as `\S`/`[^...]`
today.

## Cn decision

**Supported.** RFC 9485 / XSD Part 2 list `Cn` (unassigned) in the
category grammar, and `unicodedata` reports `Cn` for unassigned code
points so the table is generated like any other. Deviation from Go:
Go's `unicode.Categories` actually *does* include `Cn` (and `Cs`), so
this is not a Go superset — we accept `\p{Cn}` simply because RFC 9485
/XSD list it in the grammar. `Cs` remains rejected (not in the RFC 9485 category
grammar even though Go's `C` folds surrogates in).

## Case-insensitive semantics

The engine has no fold mode — `(?i)` is already a compile error in
v1 — so there is no case-folding interaction to define. Category
membership is exact: `\p{Lu}` does not match `a` under any flag
because no such flag exists. If `(?i)` lands later, RE2/Go fold
literal/class ranges via simple case folding; this spec does not
pre-decide that.

Name casing is matched exactly: `\p{lu}`, `\p{LU}`, `\p{l}` are all
compile errors even though RFC 9485's ABNF literals are
case-insensitive and Go's `canonicalName` accepts non-canonical case.
Pinned by `test_unicode_errors`; deliberate strictness for v1.

## Testing

`tests/regexp_test.oxl` gains `test_unicode_categories` and
`test_unicode_errors`; names are added to both grep lists in
`tests/run.sh` (interpreter s5 + codegen), which also flows into the
llvm/js lanes that run the whole fixture. Coverage: per-major
positive/negative, subcategories, `\P` complements, in-class unions
(`[\p{L}\p{N}_]+`), literals vs escapes, anchors/quantifier/
alternation interaction, `\p{Cn}` accepted, unknown/ malformed names
rejected, and `\pL` (brace-less) still an error.

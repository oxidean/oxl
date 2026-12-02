#!/usr/bin/env python3
# scripts/gen_unicode_categories.py — regenerate
# std/regexp/unicode_tables.oxl from this python's unicodedata.
#
#   python3 scripts/gen_unicode_categories.py
#   ./target/oxl fmt -w std/regexp/unicode_tables.oxl
#
# The emitted file holds one sorted, disjoint [lo,hi] rune-interval
# list per RFC 9485 general-category name (single-letter majors plus
# the two-letter subcategories). Majors are emitted pre-merged —
# smaller than dispatching to their subcategory tables — and C
# includes the Cs surrogate range for Go parity even though Cs is
# not itself an accepted \p{...} name.
import sys
import unicodedata

# the generated tables are only meaningful against the Unicode version
# they were cut from — refuse to emit on any other (an explicit check,
# not assert: `python3 -O` strips asserts)
if unicodedata.unidata_version != "16.0.0":
    sys.exit("unicodedata %s != pinned 16.0.0 — regenerate on the pinned Python" % unicodedata.unidata_version)

OUT = "std/regexp/unicode_tables.oxl"
MAXCP = 0x10FFFF

# accepted names, in spec order: major then its subcategories.
NAMES = [
    "L", "Ll", "Lm", "Lo", "Lt", "Lu",
    "M", "Mc", "Me", "Mn",
    "N", "Nd", "Nl", "No",
    "P", "Pc", "Pd", "Pe", "Pf", "Pi", "Po", "Ps",
    "Z", "Zl", "Zp", "Zs",
    "S", "Sc", "Sk", "Sm", "So",
    "C", "Cc", "Cf", "Cn", "Co",
]


def intervals():
    """code point -> per-name sorted disjoint [lo,hi] interval lists."""
    runs = {n: [] for n in NAMES}
    start = {n: None for n in NAMES}
    for cp in range(MAXCP + 1):
        cat = unicodedata.category(chr(cp))
        for n in NAMES:
            member = cat == n or (len(n) == 1 and cat[0] == n)
            if member and start[n] is None:
                start[n] = cp
            elif not member and start[n] is not None:
                runs[n].append((start[n], cp - 1))
                start[n] = None
    for n in NAMES:
        if start[n] is not None:
            runs[n].append((start[n], MAXCP))
    return runs


def emit(runs):
    lines = []
    lines.append("package regexp")
    lines.append("")
    lines.append("// std/regexp unicode tables — GENERATED FILE, do not edit.")
    lines.append("// Source: python3 scripts/gen_unicode_categories.py")
    lines.append("// (unicodedata %s)." % unicodedata.unidata_version)
    lines.append("// One sorted, disjoint [lo,hi] interval list per RFC 9485")
    lines.append("// general-category name; majors are pre-merged unions of")
    lines.append("// their subcategories, and C includes the Cs surrogate")
    lines.append("// range for Go parity (Cs is not an accepted name).")
    lines.append("")
    for n in NAMES:
        lines.append("// ucat_%s appends the \\p{%s} intervals to r." % (n, n))
        lines.append("fn ucat_%s(r: mut Ranges) {" % n)
        for lo, hi in runs[n]:
            lines.append("    addr(r, %d, %d)" % (lo, hi))
        lines.append("}")
        lines.append("")
    lines.append("// ucat_ranges merges category `name`'s intervals into r;")
    lines.append("// unknown names are a compile error — the accepted set is")
    lines.append("// the RFC 9485 grammar above (no scripts, no \\pL form).")
    lines.append("fn ucat_ranges(esc: str, name: str, r: mut Ranges) -> err {")
    for n in NAMES:
        lines.append('    if name == "%s" {' % n)
        lines.append("        ucat_%s(r)" % n)
        lines.append("        return nil")
        lines.append("    }")
    lines.append('    return perr("invalid character class: `\\\\" + esc + "{" + name + "}`")')
    lines.append("}")
    lines.append("")
    lines.append("// ucat_neg merges the complement of `name` — the gaps")
    lines.append("// between its sorted intervals over [0, 0x10FFFF] — into r,")
    lines.append("// so \\P{...} unions into a class like \\D-style negations.")
    lines.append("fn ucat_neg(name: str, r: mut Ranges) -> err {")
    lines.append("    t := new(Ranges{lo: mkslice(int, 0), hi: mkslice(int, 0)})")
    lines.append('    e := ucat_ranges("P", name, t)')
    lines.append("    if e != nil {")
    lines.append("        return e")
    lines.append("    }")
    lines.append("    // gap-walking assumes sorted disjoint intervals —")
    lines.append("    // normalize defensively so an unsorted or overlapping")
    lines.append("    // table is canonicalized instead of corrupting every \\P")
    lines.append("    tn := norm_ranges(t.lo, t.hi)")
    lines.append("    next := 0")
    lines.append("    i := 0")
    lines.append("    for i < len(tn.lo) {")
    lines.append("        if tn.lo[i] > next {")
    lines.append("            addr(r, next, tn.lo[i] - 1)")
    lines.append("        }")
    lines.append("        next = tn.hi[i] + 1")
    lines.append("        i = i + 1")
    lines.append("    }")
    lines.append("    if next <= 1114111 {")
    lines.append("        addr(r, next, 1114111)")
    lines.append("    }")
    lines.append("    return nil")
    lines.append("}")
    lines.append("")
    return "\n".join(lines)


def main():
    runs = intervals()
    with open(OUT, "w") as f:
        f.write(emit(runs))
    total = sum(len(v) for v in runs.values())
    print("wrote %s: %d tables, %d intervals, unidata %s"
          % (OUT, len(NAMES), total, unicodedata.unidata_version))


if __name__ == "__main__":
    sys.exit(main())

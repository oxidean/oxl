---
covers:
  - cmd/oxl/main.oxl
  - bootstrap/codegen/codegen.oxl
  - bootstrap/codegen/js.oxl
  - bootstrap/codegen/llvm.oxl
  - bootstrap/stage0/oxl.c
  - tests/run.sh
---

# #232 — test driver memory: bound per-package peak

## Root cause

Two scope-retention defects, both manifestations of oxl's scope-arena
memory model (non-own allocations are scope-lived — bulk-freed only
when the enclosing scope closes; `runtime/rt.c` `alloc_in`):

1. **Driver: no per-package scope.** `cmd_test` (`cmd/oxl/main.oxl`)
   loops `oxl test` dir args, each iteration running a full
   check+emit+cc+exec cycle. Every byte the cycle allocates — check
   tables, ASTs, `G` unit text, the emitted C — lands in the driver's
   root scope and stays allocated until process exit. Fan-out peak RSS
   is therefore the SUM of all package closures instead of the MAX.
   `oxl build`/`run` take exactly one package, so only `test` shows it.

2. **Emit: quadratic output assembly.** `genall`
   (bootstrap/codegen/codegen.oxl, mirrored in js.oxl) built the module
   text with `out = out + wjoin(g.units[i].<band>)` per live unit.
   Each concat allocates a fresh string whose predecessor is scope-lived
   garbage — O(units × emit bytes) retained. On cmd/oxl (~2.65MB C,
   ~5.6k units) the emit phase alone pinned ~7.4GB.

## Reproduction (synthetic workspace, /tmp)

11 leaf packages + root app, ~3.5k lines, leaf-chain + std imports;
each leaf ships `test_*` fns. VmRSS sampled from `/proc/<pid>/status`:

| invocation | before | after |
|---|---|---|
| `oxl build .` | 36.7 MB | 35.0 MB |
| `oxl test .` | 79.8 MB | 46.5 MB |
| `oxl test ./pk1 … ./pk11` | 413.0 MB | 84.7 MB |
| codegen emit `cmd/oxl` (~40k-line closure) | 8.52 GB | 1.82 GB |

Fan-out peak dropped from the sum of all eleven packages to ~the
largest single package's footprint (~79 MB before → ~46 MB after,
measured 84.7 MB fan-out) — scope-lived allocations no longer
accumulate; own-heap residue still sums (see Correctness invariants).

## Fix

- `cmd/oxl/main.oxl`: `cmd_test` wraps each package's
  compile+emit+cc+exec cycle in a heap try-scope
  (`rt_scope_new`/`rt_scope_join_free`, same extern pair std/http uses
  for per-conn trap containment). The join bulk-frees the cycle's
  scope-lived allocations before the next package starts. `res`'s `own`
  header survives the join; nothing reads its scope-lived payloads past
  it. A nonzero join (a trap recorded on the scope) fails the run
  with a package-named diagnostic; synchronous traps longjmp past
  the join to the task boundary as before — the scope is for memory
  bounding, not trap containment.
- `bootstrap/codegen/codegen.oxl` + `js.oxl`: new `band_push` helper;
  the final module text is one `parts` slice + one `wjoin` (pairwise
  fold — same concatenation order ⇒ byte-identical output). The
  `ginits` accumulator gets the same treatment.
- `bootstrap/codegen/llvm.oxl` (same defect, third lane): `lout_band`
  now returns a `[]str` parts list and `emit_llvm`'s module assembly
  is one `parts` + `band_push` + `wjoin` — verified byte-identical
  `.ll` emit on tests/llvm_abi_check.oxl.

## Correctness invariants

- Emitted bytes unchanged: wjoin over the same piece sequence in the
  same order. Verified byte-identical C/JS/LLVM emit on
  bootstrap/cmd/parse + tests/stdlib_test.oxl (--test); the gen1/gen2
  fixpoint in tests/run.sh is the deep gate.
- `rt_scope_new` enters a heap scope on the driver thread; the join
  restores `tls_scope` to the parent and frees the arena + tracked
  heap. `exec` calls are synchronous (posix_spawn/wait) — no
  scope-pending tasks; the join can't hang.
- `own` allocations (`new(...)` — every boxed AST node, Ck/CkRes/G/Map
  headers) are not scope-tracked and live until process exit, so they
  still SUM across the fan-out; the per-package residue is one AST +
  checker graph per package, not ~KB. Measured fan-out (11 packages)
  puts that residue at tens of MB — small vs the scope-lived share
  this fix removes, but it is the residual term if a workspace's own
  heap ever dominates. Payloads (slices/strings) are scope-lived and
  freed.

## Regression check

tests/run.sh section `== test driver mem (s12) ==` builds a 6-package
fixture workspace under $scratch, samples the driver's VmRSS via the
suite's portable `rss_kb` helper, and asserts fan-out peak < 2.5× the
heaviest single package's peak (pre-fix ≈ N×; measured 4.5× on the
fixture, 1.6× after). Empty samples (platforms without ps//proc)
degrade to a skip, not a failure.

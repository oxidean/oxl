# WI-0045 implementation log

## Status: implementing — P2.1/P2.2 committed, P2.3 partially landed

Branch `wi-0045-elf-e2e` (worktree `oxl-w335-p2`).

### Landed

- **P2.1** (`536dbf4`): ELF64 relocatable writer (`native/elf.oxl`).
- **P2.2** (`1976535`): `native/x86/enc.oxl` + `reg.oxl` — REX/ModRM/SIB
  emitters, SysV arg marshalling, prologue/epilogue, spill/reload,
  bra/brc fixups, ObjImage + R_X86_64_PC32 reloc plumbing. Allocator:
  `xcall` intervals bind callee-saved/spill across calls; dead-param
  entry locations via hasparm/parmreg/parmstk; frame_layout covers the
  sparse slot map; `verify_lir` gains the ADR-0031 call-clobber
  assertion (verified non-vacuous by disabling the restriction).
  Aggregate params encode their bound slot; prologue rep-movsb copies.
  `tests/native_x86_test.oxl` (8 tests) + `tests/x86drv.oxl` wired into
  run.sh with readelf/objdump gates.
- **P2.3 (partial)** (`c323f6f`): `x_call` — direct `e8`+PC32 reloc and
  `calli` via r10 `ff /2`; gp/xmm/stack-tail marshalling is
  cycle-safe (push-all-then-pop); `dstdead` exempts call kinds;
  callv/susp/defer/swt emit `ud2` loudly. `test_x86_call` added.

### Remaining

- P2.3 tail: `callv` (vtab dispatch), `swt` jump tables, f64 const-pool
  hardening (fimm currently materializes imm64 — see enc.oxl:506
  comment).
- P2.4: susp ops (frame layout must match rt.c; fork-6 escape per plan
  allows deferring the susp remainder as its own WI).
- P2.5: `liboxlrt.a` + `ld` link path in stage0/toolchain.
- P2.6: driver wiring `--target native` + stage0 snapshot regen (note:
  `native/x86` is not yet imported by cmd/oxl, so the snapshot does not
  cover enc.oxl — regen once the driver wires it).

### Verification notes

- Seed: `bash scripts/stage0.sh` → `target/oxl` (installed oxl v0.12.7
  is too old — no `build --test`, missing rt_host_arch).
- Regenerate snapshot: `OXL=target/oxl bash scripts/stage0.sh emit`.
- Fixture encodes: `target/oxl build tests/x86drv.oxl -o /tmp/d` then
  `/tmp/d /tmp/x.o` (fixture is hardcoded `spill.oxl`).
- Dev-driver LIR+alloc dumps: `target/oxl build
  bootstrap/cmd/codegen -o /tmp/cg`, then
  `/tmp/cg --emit lir-alloc bootstrap/codegen/native/testdata/<f>.oxl`.
- Full-suite prefix (self-build fixpoint through the x86 section):
  `head -383 tests/run.sh > tests/.run-prefix.sh && bash
  tests/.run-prefix.sh "$PWD/target/oxl"`.

## 2025-… (P2.3 tail landed — callv end-to-end)

callv interface dispatch verified end-to-end on
`bootstrap/codegen/native/testdata/iface.oxl` — prints
`12 30 42 23 11 6`, exit 0 (linked manually against rt.c + a stub
`o_desc_tab`; desc-table emission is still deferred).

- lower.oxl: receiver marshalling + name binding (`fn (p Pt)`, `mut`,
  `self` alias), hidden sret param[0] + `ret` copy for aggregate
  returns, pair-typed call exprs re-fetch `op.b` on `ret` (rdx half),
  `lconv_if` at let/assign/ret/arg seams, `lbox` (mirrors C lane
  `giface_wrap_v`: own/ref/mut→ptr, value→`rt_alloc_own` box copy,
  iface→iface→rewrap `{&inner,newvtab}`), `limidx` vtab slot index,
  `lvt_name` `.Lvt_<w>_<impl>`, post-drain worklist so queued vtab
  insts re-drain, `lty_call` builtin arm (`ftoi`→int, `atof`→float),
  `ftoi`/`itof` emit inline `un "cv"`, `lexpr_lit` off2 fix,
  `laddr` returns ptr vreg for own/ref/mut locals (mut receiver stores).
- lir.oxl: `LVTab`/`LirProg.vtabs`, `L` fields `cc_m`/`fret1`/`fretp`/
  `vts`/`vtl`, `callv name[idx] vt=%v(recv) -> dst, b` dump form.
- x86/enc.oxl: `x_call` marshal+tail refactor shared with `x_callv`
  (`lea r10,[vtab+i*5]; call *r10` — uniform 5B slots), retk2 stores
  `rdx→o.b`, vtab emission after fn loop (`m:`=E9+PC32 reloc,
  `u:`=ud2 pad, `f:`=jmp to 17B `.Lfw` forwarder that hops through the
  boxed inner pair), `.Lstr`/`.Lf64` local ObjSyms (sec 2) +
  local-first stable partition of `img.syms` before ELF write,
  `f64bytes` via `rt_mkbuf`/`rt_field_set_f64`/`rt_field_u8` (oxl has
  no `>>`; `/2^n` breaks on sign-bit doubles), epilogue REX fix
  (`rex(1,4,0,0)` emitted 0x58=`pop rax` → `rex(1,0,0,0)`), `x_ret`
  swap-safe (v[1] living in rax loads before rax store), reloc addend
  no longer adds `e.fnbase` (positions already absolute), `main` emits
  as `oxl_main` (rt.c entry contract).
- tests: `iface.oxl` fixture (value+mut receivers, pair returns
  through callv, iface→iface rewrap, f64 const); `native_x86_test`
  gains `test_x86_callv`/`test_x86_ret2`/`test_x86_f64` and counts
  globals only (local `.L*` syms now coexist); `x86drv` takes optional
  argv[2] src fixture and prints check+lower diags; run.sh x86 section
  requires the three new tests.
- Full-suite prefix through sect 9 (x86 encode+ELF): green.

### Corpus survey (native lane, P2.3 state)

`tests/methods.oxl`, `errors_as.oxl`, `container_heap.oxl`, `pairfwd`,
`shadow_callee`, `archive_hostile` all still diag — but every diag is
a known later-phase gap, not a callv regression:

- UFCS `norm(p)`-style method calls unresolved (lcallee needs method
  lookup by first-arg type).
- `box` builtin (typed err payloads) unhandled in `lexpr_call`.
- match-arm payload bindings (`Shape.Circle(r)`) unresolved — `levar`
  binding seam.
- closures "lifted — env-struct body lowering is P2" (susp-adjacent).
- susp machinery → P2.4.

### Deferred notes

- `g:`/`fn:` leag syms referenced but never emitted (globals not in
  object) — later phase.
- `swt` never emitted by lower (match→cmp chains) — no encoder work.
- Extern str args expect SysV aggregate passing, not by-addr — the
  reason `println(strcat(..))` OOMs; extern-ABI marshalling gap.

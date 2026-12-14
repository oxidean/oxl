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

## 2025-… (fork-6 carve activated — C6 exercised)

P2.4 scope reality: the susp lane needs RtPoll frame state machines
(CPS splitting at susp-call sites, byte-compatible rt.c frame layout),
defer thunk envs, and closure env structs — a WI of its own, not a
tail. Per C6 the carve is now ACTIVE:

- `ObjImage.diags` + `Enc.diags`/`carved` — the encoder reports
  `fork-6 carve: <qn> uses susp op k<n>` once per fn+op kind; ud2
  remains the byte backstop. x86drv prints `enc:` diags.
- `tests/native_carve.txt` — 38 corpus files tagged by running every
  `tests/*.oxl` through x86drv and collecting fork-6 emitters
  (defer/closure/susp users). The P2.6 lane gate reads + refreshes it;
  a non-listed file emitting fork-6 is a regression.
- spec.md C6 amended (same change, per contract); susp remainder
  re-filed as WI-0049-native-backend-susp-frames.
- test_x86_fork6 asserts the diagnostic on defer.oxl.

Also fixed en route: call results stored into dead vregs (unused
`call` dsts, e.g. `rt_sleep`'s) hit the deliberate `slotoff` bounds
trap — `x_call_ret` now skips stores when `vhome(dst)==0`. That would
have trapped ANY program with a dropped call result.

### WI-0049 scope sketch (for the re-filed susp lane)

- k_frame/k_deferp/k_deferr/k_clos → RtPoll protocol: frame struct
  layout byte-matching rt.c (`RtFrame`/`RtTask` fields), poll/ready/
  cancel edges, resume-point numbering, `clos` env capture, defer
  thunk env structs (`rt_defer_push`/`rt_defer_drain_to` exist).
- Reference: C lane `gframe*`/`gdefer`/`gsusp*` in codegen.oxl +
  rt.c executor (~lines 208-800).
- Unblocks the 40 carved corpus entries (tests/native_carve.txt).

## 2025-… (P2.5 link path landed — full native e2e)

- `scripts/stage0.sh rt` (now also chained from `build`): compiles
  `runtime/rt.c` with `-DOXL_NET -DOXL_MATH -DOXL_CRYPTO` (-DOXL_SQLITE
  only when `LANG_SQLITE_SRC` supplies headers) into
  `target/liboxlrt.a` via `ar rcsD`.
- `bootstrap/codegen/native/link.oxl` (new, C4): `crt_probe()`
  walks `cc|gcc -print-file-name=crt1.o` -> `/usr/lib /usr/lib64
  /usr/lib/x86_64-linux-gnu /lib64 /lib/x86_64-linux-gnu` ->
  `LANG_CRT_DIR`, returning the searched list for the diagnostic.
  `link_obj(img, obj, out, rta, rtsrc, scratch)` runs
  `ld -o out crt1.o crti.o <obj> <cond objs> liboxlrt.a <cond libs>
  -lc -lpthread -lm crtn.o -dynamic-linker /lib64/ld-linux-x86-64.so.2`
  + `LANG_LDFLAGS`. sqlite needle on `img.exts` compiles an
  -DOXL_SQLITE rt.o shim + amalgamation obj when LANG_SQLITE_SRC set,
  else adds `-lsqlite3`.
- enc.oxl: `o_desc_tab` (88B zero RtTypeDesc row) + `o_desc_tab_n`
  (8B zero) global rodata syms appended before the `img.rodata`
  snapshot — rt.c's `desc_at` references them unconditionally, so
  every native binary needs them; stub until real desc emit lands.
- x86drv `link` mode (argv[3]) refuses to link when fork-6 diags are
  present; verified e2e: iface.oxl -> .o -> ld link -> binary prints
  `12 30 42 23 11 6`, exit 0, no manual stubs.
- run.sh: native-link block appended to the x86 section (guarded by
  `command -v ld` + `target/liboxlrt.a`); asserts binary output
  matches `12\n30\n42\n23\n11\n6`. The crt-probe failure diagnostic
  is host-dependent (needs a host genuinely lacking crt) — noted in
  the section comment.
- native_x86_test: `nfns()` counts global .text syms (desc stubs are
  global rodata now); `test_x86_f64` asserts both stub syms exist.

## 2025-… (P2.6 driver lane + run.sh gate landed)

- main.oxl: `compile_res`'s native emit branch — `native.lower` +
  alloc + post-alloc verify + encode into `res.img` (CRes gained the
  field); a spelled non-x86_64-linux `--triple` rejects with a
  phase-2 diag. `emit_and_native` mirrors emit_and_llvm: scratch
  out.o, liboxlrt.a required (runtime_dir probe), `native.link_obj`
  runs ld; `--emit-obj` keeps `<out>.o`. `emit_native_only` writes
  the object at `-o` (emit_name default `out.o`). Both emit paths
  check `img.diags` BEFORE writing — a diag'd build leaves no
  artifact. Flag gates: `--emit-obj` needs `build --target native`;
  `--emit-only` needs `test` or `build --target native`; usage text
  lists `js|llvm|native`.
- lower.oxl: `lower()` skips extern decls (link inputs, never defs);
  `ltest_main` builds the `oxl test` harness main (calls each test_,
  prints `  <name> ... ok`); under testm the program's own `main` is
  skipped (oxl_main double-define). Extern SysV ABI: `OxlStr`/
  `RtSlice`-shaped aggregate args passed by value split into
  eightbytes via `lsplit_arg` (applied in lexpr_call's arg loop +
  every builtin `rt_*` site — strcat/streq/str_cmp/println/atoi/
  mkslice/...); ≤16B aggregate returns marshal rax:rdx into a caller
  slot via `lret_agg` (retk==2 call dsts); >16B (`rt_mkslice`) take
  sret; extern calls use bare C names (`rt_*`, not `pkg.rt_*`);
  `lcstr_str` wraps char* -> `rt_str` for cstr print args.
- enc.oxl `x_encode_fn`: callee-saved `saves` pushes now emit BEFORE
  the arg-bind sequence — params homed in rbx/r12–r15 (incl. stack-
  param loads) clobbered the caller's registers before saving them
  (broke 14-arg `spill`). `x_copy` stages dst+src through r10 via
  push/pop — rep-movsb bound rdi before reading a src vreg homed in
  rdi (uninit-slot self-copy — broke `pick2`).
- regalloc.oxl: new `block_rpo` (reverse post-order over CFG edges);
  `positions()` + the `cpos` loop number ops in RPO, not block-array
  order — `lmatch` creates its join block FIRST so array order ranked
  join ops before arm ops while execution runs arms-then-join;
  fretp's `rax` looked dead early and got reused inside an arm
  (broke `cls`/testdata match). `positions()`/`split_spills` treat
  `aux==2` call `o.b` as a DEF (rdx second result) not a use — pair
  returns lost rdx to a reload-from-home (broke `spill`).
- tests/run.sh "oxl build --target native: lane gate" (ld +
  liboxlrt.a gated): parity table (examples/hello + testdata
  {add,logic,match,spill} — stdout+rc byte-match vs C lane), carve
  check (every native_carve.txt entry refuses with fork-6), tripwire
  (no unlisted tests/*.oxl may emit fork-6), `.o` double-emit cmp,
  `--emit-obj` keeps `<out>.o`, `--triple` rejection, `run`/`test`
  smokes. Out of corpus: slice_oob/slice_range (trap-expectation —
  no bounds/range checks in the native lane yet: C lane rt-traps,
  native walks off the slice — phase-2 gap), testdata iface
  (pair-return iface dispatch crashes mid-run — deeper gap).
- tests/native_carve.txt regenerated — 40 entries (the pre-fix
  encoder crashed on susp users, undercounting: zero_str/js_ident/
  pairfwd joined; x25519_test moved to the lower-diags bucket).
- ci.yml: `native-obj-xhost` (ubuntu+macOS emit legs upload .o
  artifacts) + `native-obj-compare` (cmp across hosts) — encoder
  bytes must be host-independent; --emit-only needs neither ld nor
  cc so macOS emits an ELF it can't link.
- bootstrap/stage0/oxl.c regenerated via `OXL=target/oxl bash
  scripts/stage0.sh emit` — the installed v0.12.7 seed embeds a
  stale rt.c (no rt_host_arch); the built seed stages the live tree.
- `oxl fmt -w` pass on touched .oxl.
- Tool note: the file-edit tool reports "Parse error" on .oxl but
  the replacement lands anyway — caused one run.sh duplication +
  one no-op python rewrite; verified by grep after each edit.

## Review/ship phase (2026-12-13)

- Merged main into wi-0045-elf-e2e at 4e549bf — pulled WI-0044 squash
  (e7ec4a9), archive state (636a004), ci-retry fix (#355), check-lane
  fix (#356), ship-gate record (#358), docs bumps. Post-merge
  adaptations: main dropped char literals and interface-decl `fn` —
  updated native sources/testdata/tests; re-swept native_carve.txt
  (101 entries against grown tests/ corpus); oxfmt pass; stage-0
  snapshot regenerated. Full tests/run.sh target/oxl: ALL TESTS PASSED.
- PR #362 open: feat(codegen): native backend phase 2 — x86_64 + ELF
  end-to-end (#335 WI-0045). 32 files +28421/−13284 (reviewable
  surface 31 files +5675/−49 excl. generated stage0/oxl.c).
- fix(stage0): portable ar flags (rcsD||rcs) — BSD ar on macOS
  rejects -D; b2963ad. xhost legs + native-obj-compare GREEN.
- ox-agent: tdd run collected pass_with_notes → implementation run
  collected pass → state verifying (code-review skill dispatched;
  covered by two independent review subagents + PR review loop).
- Pending: build-test legs (ubuntu/macOS/windows), CodeRabbit
  verdict on b2963ad (check-run QUEUED — may be quota-blocked),
  reviewer findings → fix → merge → main-CI watch → shipping.
- CI-driven fixes on #362:
  * fix(stage0) b2963ad: ar rcsD||rcs — BSD ar (macOS) rejects -D.
  * fix(codegen) 5c85a72: rsp 16-alignment through the x86 prologue —
    odd callee-saved counts left rsp≡8; glibc movaps faulted (CI
    ubuntu td-* rc=139; latent on Arch). Frame grows one slot when
    (8*ncs+tot)%16!=0. Verified in ubuntu:24.04 docker repro.
  * chore(stage0) c7c44e1: snapshot regen — P2.6 driver wiring pulled
    native/x86 into the cmd/oxl emit, so enc.oxl changes now DO drift
    the snapshot (earlier DCE note superseded).
- Verification stage: code-review run collected pass_with_notes —
  two independent subagent reviews (codegen core, driver/test/CI)
  found 2 high / 4 med / 6 low; all actioned in a8d2bb6:
  * enc: post-split width table for call marshal (e.vw = a.vw) —
    split f64 vregs had been marshalled via rax not xmm0
  * enc: sretoff now includes 8*ncs, computed after saves sizing,
    stash written after sub rsp (was: wild rep movsb on sret+push
    overlaps)
  * enc: diag-laden programs get a susp-op-kind scan instead of
    alloc+encode — dead vregs from failed lowering had trapped the
    compiler (rt_trap 10 SIGABRT); fork-6 carve tags preserved so the
    lane gate holds. db_sql + extra_aws proved real carve users
    (crash had masked them) — tagged, list now 103
  * enc: rtret += rt_ftoa/rt_ftoa_p; lower: ftoa 16B sret marshal;
    lbuiltin_known + lty_builtin += ftoi/itof/ftoa
  * reg: bound_saves class-gates fp preg ids (no more spurious xmm
    pushes)
  * link: LANG_LDFLAGS whitespace-split; driver: --emit-obj+--emit-only
    conflict diag, --triple linux-x64-only, scratch dirs after diag
    check; stage0 sqlite attempt unconditional w/ fallback
  * run.sh: native sections host-gated linux/x86_64 (crt_probe can't
    run on macOS despite ld+archive); nat_trip fails on rc>128
- verify run collected pass → WI-0045 advanced to shipping.
- tests/run.sh ALL TESTS PASSED post-fixes; ubuntu:24.04 docker repro
  green on every case; db_sql busy-exec is a known load flake.
- Pending: CI on a8d2bb6 → merge #362 → main CI → ship.

## Review round on 3ea935d (CodeRabbit CHANGES_REQUESTED, 10+2 findings)

All findings verified real and fixed in one batch:

- reg.oxl: xmm14 removed from the allocatable fp file — it was the
  calli/callv staging target and could clobber a live fp arg
- lower: lvt_name length-prefixes component 1 (lsym `__`/`_HH` output
  made `("a_","b")` vs `("a","_b")` collide); lret_agg stores use the
  per-eightbyte class width (a w64 st of an SSE vreg wrote the reg
  NUMBER's bits); lexpr_call marks extern k_call ops o.w=1 so rtabi
  can't re-expand lsplitv-split args (explicit rt_streq was
  double-expanded); testm+only skips unselected test_* bodies so
  their carved code never reaches the encoder; fmod lowers to a real
  k_call (was an fbin with an encoder-level call — invisible to the
  call-clobber interval rules; every xmm is caller-saved)
- enc: prologue reserves the frame BEFORE inspp stores/arg pushes
  (deep spill slots sat inside the transient push region); x_ret sret
  loads the err operand into rdx before the rax ptr write;
  x_call_ret picks second-result regs per class ({int,float} and
  {float,int} both read rax+xmm0); x_marshal_args keeps operand+offset
  in parallel tables (the v*64+off packing corrupted slot-encoded
  operands); x_call gates the header writeback on v0 != -1 so a
  spilled dst-addr still copies; fmod reloc is PLT32; x_fbin fmod
  path replaced by a loud diag
- testdata/strcat5.oxl: 5-param + concat spill-pressure fixture with
  a 4-param control (parity table); fixfmod runs E2E native-only;
  test probe requires an in-body marker and rejects BAD
- Verified: native_x86 12/12, native_lir 16/16, all 19 emit fixtures
  clean, explicit-extern rt_streq probe returns 1/0, iface/mixargs/
  sretfwd/fixarith/strcat5/fixfmod all run correct, full run.sh
  ALL TESTS PASSED
- Pending: CI on this head → dispositions + resolve → merge #362
- ec7d05e pushed: all 10 threads resolved, dispositions posted,
  @coderabbitai review re-triggered (hourly allowance may delay it —
  substitute path stands); CI running on ec7d05e.

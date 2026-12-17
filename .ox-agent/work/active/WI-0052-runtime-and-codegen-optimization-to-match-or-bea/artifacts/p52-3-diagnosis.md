# P52.3 diagnosis — native codegen quality (profile-first)

Stage gate: `loops` native ≥ oxl-C; `fib` native ≤ go.
Method: build `bench/corpus/{loops,fib}.oxl` in both lanes
(`--target c`, `--target native`), objdump the hot path, count
instructions; compare against the go lane's emitted loop.

Host: wsl-x86_64, `target/oxl` = feat/wi-0052-own-audit tip
(post-P52.2 freelist; runtime-neutral for these benches).

## Measured wall times (3 reps, steady)

| bench   | oxl-c | oxl-native | go  | gate           | status        |
|---------|-------|------------|-----|----------------|---------------|
| loops   | 8ms   | **14ms**   | 9ms | native ≥ oxl-c | FAIL (1.75×)  |
| fib     | 21ms  | 19ms       | 15ms| native ≤ go    | FAIL (1.27×)  |

## Hot-path op counts

| site            | native | oxl-c | go |
|-----------------|--------|-------|----|
| loops loop body | **44** | 7*    | 10 |
| fib whole fn    | 53     | 225†  | 33 |

\* the C lane's integer chain `acc += i*3+1` was closed-form folded by
cc — its remaining loop is the 7-insn FP half only. The native backend
must beat it on instruction diet, not rely on folding.
† 225 includes cold defer-drain paths; every recursion still pays
`rt_defer_mark` + `rt_defer_drain_to` calls, which is why native's 53
already edges it despite per-op bloat.

## Where the 44 insns/iter come from (native `loops`)

The LIR is clean — 15 ops per iteration (`cmp.lt`+`brc`, mul, adds,
cv, fimm, fmul, fadd, three SSA-update movs). All bloat is
encoder-side in `bootstrap/codegen/native/x86/enc.oxl`, which uses a
fixed-scratch convention: every op computes into r11 (GP) or xmm15
(FP) then `st_vreg` copies to the destination's home.

1. **Scratch round-trips** (dominant, ~18 insns/iter): every bin/fbin
   does `ld_vreg→r11/xmm15 ; op ; st_vreg→dst`, and the *next* op's
   `ld_vreg` copies it right back. `facc`'s update runs
   `cvtsi2sd→xmm15→xmm0→xmm15→xmm1→xmm15→(mul)→xmm2 / spill→xmm15→
   xmm0→xmm15→(add)→xmm1→xmm15→spill` — ~10 movsd copies + a stack
   round-trip per iteration for what is `mulsd`+`addsd`.
2. **`movabs` per constant, per iteration** (~6 insns/iter):
   `imm %v, 3` / `imm %v, 1` / `imm %v, 2000000` all emit the 10-byte
   `movabs $imm64` inside the loop, then mov to the vreg's home.
3. **cmp+brc unfused** (~7 insns/branch): `k_cmp` materializes a bool
   (`cmp+setcc+movzbl`), `k_brc` then re-tests it (`test+jne+jmp`).
   Fused it's `cmp $imm` + one `jcc`.
4. **Loop-variant reloads**: `n` is slot-bound — `mov -0xa0(%rbp),%r10`
   every guard eval; `facc` spills/reloads around every FP op.
5. **Push/pop reg bounce**: arg moves encode as `push %r10; pop %rdi`
   (seen in fib call setup) instead of `mov`.
6. **Dead jump**: `e9 00 00 00 00` — `jmp` to the next address.

fib shows the same five patterns in miniature: `push/pop` for rdi/arg,
`movabs $2` twice, `setl+movzbl+2×mov+test+jne+jmp` for `n<2`.

## Fix list (evidence-ordered)

| # | fix | layer | est. win |
|---|-----|-------|----------|
| F1 | cmp→brc fusion: when a `k_cmp` bool vreg feeds only the next `k_brc`, emit `cmp a,b` + direct `jcc` (skip setcc/movzbl/test/jmp) | enc | −5/branch |
| F2 | dst-in-place compute: bin/fbin/cv/un compute into dst's preg directly when dst is reg-bound (`mulsd xmm_dst,b`) — kills the scratch bounce | enc | −8..10/iter |
| F3 | imm diet: `imm` fits imm32 → `mov $imm32,r32` (5B not 10B); fold imm vregs into `alu`/`imul`/`cmp` imm-operand forms where legal | enc | −4..6/iter |
| F4 | arg moves via `mov_rr` not push/pop when src is reg-bound | enc call path | −1/call |
| F5 | elide `jmp $+5` fallthrough | enc bra/brc | −1/block |

Deliberately out of scope for P52.3: real coalescing in the linear
scan (the `mov %v3,%v14` back-edge copies survive — smaller win than
F1-F3 and entangled with live ranges), spill reduction beyond what
F2 frees, strength reduction, bounds-check elision (no slice ops in
either hot loop — evidence for it lives in a different bench).

## Success bar

- loops: ≥8ms-equivalent (parity with oxl-c). At ~12-14 insns/iter of
  cheap ops vs the C lane's latency-bound 7-insn FP chain, parity is
  the honest target; beating it outright is plausible but not assumed.
- fib: ≤15ms-equivalent. ~30 insns/call vs go's 33 with no defer
  calls — under-go is the design point.


## Update — fp call preservation and immediate propagation

Validated on the uncommitted tranche before commit:

- `tests/native_lir_test.oxl`: 16/16 ok
- `tests/native_x86_test.oxl`: 12/12 ok
- full `tests/run.sh target/oxl`: `ALL TESTS PASSED` (log
  `/tmp/runsh-wi0052-p523-fp2.log`, rc 0), including the self-host
  fixpoint and fmt gate

Local medians after the tranche (7 runs, first dropped; WSL x86_64):

| bench | oxl-c | oxl-native | go | reading |
|-------|-------|------------|----|---------|
| loops | 1.65ms | 3.93ms | 2.51ms | improved from ~6.88ms, still behind both |
| fib | 15.00ms | 13.53ms | 8.30ms | now beats oxl-c, still behind go |

The fp accumulator now stays in an xmm register through the hot loop;
explicit spill/reload edges appear only around clobbering runtime
calls. Three-operand `imul` reads a reg-bound source directly. The
remaining loops gap is dominated by the slot-resident loop bound,
mutable-update copy chains, and fp copy propagation; those are the
next P52.3 candidates rather than evidence against the shipped fp
safety model.


## Update — constant spill-slot rematerialization and review hardening

Validated on the uncommitted tranche before commit:

- `tests/native_lir_test.oxl`: pass, including the new
  `test_lir_constslot_remat` shape test
- `tests/native_x86_test.oxl`: pass
- `fpargsave` C/native outputs both `9` (regression coverage for an fp
  param live across an entry-block call)
- `immjoin` C/native outputs both `7\n0`
- stage0 emit/build succeeded

Local medians after constant spill-slot rematerialization (7 runs,
first dropped; WSL x86_64, noisy shared host):

| bench | oxl-c | oxl-native | reading |
|-------|-------|------------|---------|
| loops | 1.56ms | 3.28ms | improved from the prior 3.93ms local median; still behind oxl-c |
| loops bench-driver | 1.39ms | 3.56ms | same direction under the ADR-0036 driver |

The bound now rematerializes as a loop-local immediate instead of a
hot spill reload. The remaining gap is dominated by mutable-update
copy/slot traffic and the fp accumulator shape, not by the loop-bound
constant.

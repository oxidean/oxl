# WI-0050 loop-scope coverage snapshot

Generated with `OXL_LOOP_SCOPES=1` on the review-fix worktree. Rows are checker decision events, not stable unique source-site IDs: generic/context rechecking can repeat a loop, and some synthetic or rewritten loops report `@-1`. Exact duplicate rows are therefore counted both raw and deduplicated by row text.

## Compiler corpus (`bootstrap/cmd/codegen cmd/oxl`)

- raw decision rows: **1696** — wrap 32, no-alloc 116, bail 1548
- exact-row dedupe: **879** — wrap 27, no-alloc 91, bail 761

| area | rows | wrap | no-alloc | bail |
| --- | ---: | ---: | ---: | ---: |
| std | 73 | 2 | 11 | 60 |
| cmd | 351 | 12 | 50 | 289 |
| bootstrap | 1272 | 18 | 55 | 1199 |
| other | 0 | 0 | 0 | 0 |

The large bail count is expected for the compiler corpus: most loops write string, slice, map, or aggregate state outside the loop and must keep whole-function timing. This is the conservative fail-closed contract, not a correctness failure.

## Focused fixture matrix (`tests/check_lscope_test` runtime checker probes)

Raw rows: **71** — wrap 10, no-alloc 4, bail 57.

| fixture | wrap | no-alloc | bail |
| --- | ---: | ---: | ---: |
| `alias.oxl` | 0 | 0 | 1 |
| `ascallbail.oxl` | 0 | 0 | 1 |
| `asmatchargbail.oxl` | 0 | 0 | 1 |
| `branchrestoreprobe.oxl` | 0 | 0 | 1 |
| `callalias.oxl` | 0 | 0 | 1 |
| `callbail.oxl` | 0 | 0 | 1 |
| `channelpubprobe.oxl` | 0 | 0 | 1 |
| `closurebail.oxl` | 0 | 0 | 1 |
| `condallocnoalloc.oxl` | 0 | 1 | 0 |
| `condcallprobe.oxl` | 0 | 0 | 1 |
| `curscope.oxl` | 0 | 0 | 1 |
| `curscopecallee.oxl` | 0 | 0 | 1 |
| `deferbail.oxl` | 0 | 0 | 1 |
| `enumctorprobe.oxl` | 0 | 0 | 1 |
| `fieldpropprobe.oxl` | 0 | 0 | 1 |
| `framesusp.oxl` | 1 | 0 | 0 |
| `globalaliasprobe.oxl` | 0 | 0 | 1 |
| `globalboxprobe.oxl` | 0 | 0 | 1 |
| `globalslicealiasprobe.oxl` | 0 | 0 | 1 |
| `globalsliceargaliasprobe.oxl` | 0 | 0 | 1 |
| `globalsliceassignprobe.oxl` | 0 | 0 | 1 |
| `globalsliceparamaliasprobe.oxl` | 0 | 0 | 1 |
| `globalstoreprobes.oxl` | 0 | 0 | 3 |
| `indexaliasprobe.oxl` | 0 | 0 | 1 |
| `indexfreshprobe.oxl` | 1 | 0 | 0 |
| `indexpropprobe.oxl` | 0 | 0 | 1 |
| `indirectprobe.oxl` | 0 | 0 | 1 |
| `let2closureprobe.oxl` | 0 | 0 | 1 |
| `loopcarriedprobe.oxl` | 0 | 0 | 2 |
| `matchargbail.oxl` | 0 | 0 | 1 |
| `matchcurscope.oxl` | 0 | 0 | 1 |
| `matchpayloadprobe.oxl` | 0 | 0 | 1 |
| `matchval.oxl` | 0 | 0 | 1 |
| `methodsuspprobe.oxl` | 0 | 0 | 1 |
| `noalloc.oxl` | 0 | 2 | 0 |
| `outerwrite.oxl` | 0 | 0 | 1 |
| `pushglobalprobe.oxl` | 0 | 0 | 1 |
| `pushlocalprobe.oxl` | 1 | 0 | 0 |
| `pushparamprobe.oxl` | 0 | 0 | 1 |
| `readcall.oxl` | 1 | 0 | 0 |
| `retallocscalar.oxl` | 1 | 0 | 0 |
| `retarena.oxl` | 1 | 0 | 0 |
| `retcall.oxl` | 1 | 0 | 0 |
| `retcarryprobes.oxl` | 0 | 0 | 7 |
| `retouterbail.oxl` | 0 | 0 | 1 |
| `retscalar.oxl` | 0 | 1 | 0 |
| `retscanafter.oxl` | 0 | 0 | 1 |
| `rootlessprobes.oxl` | 0 | 0 | 3 |
| `sarmclosureprobe.oxl` | 0 | 0 | 2 |
| `selfshadowprobe.oxl` | 0 | 0 | 1 |
| `sendpubdirectprobe.oxl` | 0 | 0 | 1 |
| `spawnowner.oxl` | 1 | 0 | 0 |
| `spawnpubprobe.oxl` | 0 | 0 | 1 |
| `susptargetprobe.oxl` | 0 | 0 | 1 |
| `viewalias.oxl` | 0 | 0 | 1 |
| `wrap.oxl` | 2 | 0 | 0 |
| `writepathprobe.oxl` | 0 | 0 | 1 |

## Regeneration

```sh
./target/oxl build --target c bootstrap/cmd/codegen -o /tmp/bt-codegen
OXL_LOOP_SCOPES=1 /tmp/bt-codegen cmd/oxl >/dev/null 2>compiler.log
./target/oxl build --target c --test tests/check_lscope_test.oxl -o /tmp/check-lscope
OXL_LOOP_SCOPES=1 /tmp/check-lscope >fixtures.log 2>&1
```

Rows use the stable prefix `lscope <file> <fn> @<pos> verdict=<wrap|no-alloc|bail> <reason>`.

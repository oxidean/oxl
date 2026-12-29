# WI-0056 discovery — #413 ceff fail-closed

## The hole

`lscope_ceff_bad` (bootstrap/check/check.oxl:9418): a missing
`ceffm` entry returns 0 (benign) for ANY callee shape. But
`ceff_add` (10853) never installs an entry when:

- `len(ck.cur_fn) == 0` — call recorded outside a fn (global init)
- `parser.nlo(f) < 0` — callee expr has no source position

So a statically resolved USER callee whose call-site key was never
recorded is treated as effect-free — fail-open. Builtins and enum
constructors legitimately have no entries and must stay exempt.

## Key machinery

- `ceff_key(caller,file,f)` = `caller|file|lo` (10849)
- `ceffm` caller-scoped map, `ceffxm` file|lo map for postpass scans
- `ceffv[]` CEff{caller, qn, kind, args}; kind 1=opaque, 3=?;
  `geff_bits(qn)` lattice: 1=global-write, 2=param-write,
  4=scope-observe, 8=chan/task-publish (decoded at 9452-9467)
- `ceff_add` call sites: ~6346, 6369, 6394, 6547, 7065, 7282, 7314
  — audit which record user callees vs builtins/ctors
- `lscope_ceff_bad` callers: `lscope_eff_walk` (9486) via
  `lscope_eff_list` (9472) — mode-2 post-fixpoint sweep

## Fix shape (for specify/plan)

Missing key + statically resolved user callee → set `ck.lswhy`
fail-closed reason (probably 4 "opaque" or new) instead of return 0.
Keep exemptions precise: identify builtin/enum-ctor callees by
resolution path, not by key absence.

## Tests

`tests/check_lscope_test.oxl` (~70 cases) + `tests/testdata/lscope/`;
add regression for position-less callee expr reaching a user fn.

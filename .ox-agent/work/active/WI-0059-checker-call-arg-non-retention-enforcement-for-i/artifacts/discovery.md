# WI-0059 discovery — #403 call-arg non-retention enforcement

## The hole (ADR-0035:66-72)

Contract: arena value passed as call arg assumed NOT retained.
Nothing enforces it: callee doing `g = s` (file-scope store of a
`str` param) → no diagnostic → iteration-arena data dangles after
`rt_scope_leave`.

## Existing machinery to extend

- `lscope_callarg_bails` (check.oxl:8700): decides if a call ARG
  expression is unsafe to pass — checks nested matches, taint
  roots, alias/bound lists, container types. Currently only gates
  OUTER/alias storage; loop-local arena args pass freely.
- `geff` effect lattice per fn qname (geff_bits/geff_mark
  10831-10846): bit1=global-write-of-arena-capable,
  bit2=param-write-through-writable-storage, bit4=scope-observe,
  bit8=chan/task publish.
- `eff_assign_scan` (~11130): seeds bit1 when assigning
  arena-capable (`may_hold_arena`) value to file-scope root;
  bit2 for writes through param-rooted storage.
- `eff_param_write_ty` (~10896): classifies param types whose
  writes are visible post-return (mut/ref/slice/chan/shared/iface/own).
- `ceffv` per-call-site entries + `ceffm`/`ceffxm` maps feed
  `lscope_ceff_bad` → `lscope_eff_walk` in the mode-2 sweep.

## The gap precisely

geff bit1 fires on "callee writes arena-capable DATA to file
scope" — but for `g = s` where s is a `str` param: is `str`
`may_hold_arena`? If yes bit1 already marks the callee — then the
missing piece is `lscope_callarg_bails`/`lscope_ceff_bad` treating
"callee has bit1" as bail-worthy for ARGS THAT ARE ARENA-CAPABLE
(loop-local counts — retention is the issue, not escape). Verify
which side is actually missing: effect recording vs call-site
consumption. CodeRabbit found it on #396; ADR amendment deferred
enforcement to this issue.

## Tests

`tests/check_lscope_test.oxl` — add callee-retention cases
(param stored to file-scope/global, param pushed to global slice,
param sent on chan? — chan is bit8 already); kill-switch parity.

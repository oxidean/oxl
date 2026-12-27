# WI-0057 discovery — #414 same-scope orphan chan deadlock

## The deadlock

`scope { ch := smkchan(Kick,0,curscope()); go waitkick(ch); return 7 }`

- Scope's join (`join_scope`/`rt_scope_join_wait`, rt.c:1649) waits
  on `s->pending > 0`
- Worker is a CHILD of the same scope → holds pending
- Worker parked on scope's OWN chan → only `scope_chans_teardown`
  releases it
- Teardown runs AFTER join (rt_scope_finish:1679,
  rt_scope_close_chans:2577) → circular wait

## Documented ordering (rt.c:2565-2576)

Close-before-join rejected deliberately: it would cut off children
still communicating legitimately. The comment already names this
exact orphan shape "a program bug in the join model, consistent
across exit paths" — #414 wants it FIXED, not just documented.

## Machinery

- `scope_chans_teardown` (2548): detaches `s->chans` list under mu,
  `rt_chan_teardown` each — wakes parked senders/receivers?
- `rt_scope_close_chans` (2577): return-drain path closes chans
  before parent join but after own join
- `rt_scope_finish` (1671): dead=1, unlink, detach children,
  chans_teardown, heap_free, arena free
- `rt_chan_teardown` internals + WK_* park kinds determine whether
  chan-close wakes parked workers with error vs leaves them parked

## Fix directions (for brainstorm/specify)

(a) chan teardown wakes same-scope parked workers with a
    scope-closing error so they can exit and drain pending;
(b) join detects "all remaining pending are chan-parked on own
    scope's chans" and force-teardown those chans;
(c) document-only rejection if maintainers rule it a program bug —
    issue asks for a fix though.

## Tests

runtime C tests — find scope/chan test files (tests/ or runtime/
tests); repro shape from issue body.

# Ownership & Memory Semantics (v0)

Implements the approved design doc's memory model. This file is the
contract the typechecker, codegen, and runtime are built against.

## Object kinds

| Kind | Written | Lifetime | Check |
|---|---|---|---|
| Value | `x := v`, params | lexical (stack/inline) | none |
| Borrowed ref | `ref T` param/field | tied to lender's scope | dangling |
| Mutable ref | `mut T` param | exclusive while live | aliasing + dangling |
| Owned heap | `own T` | explicit / scope arena | moved-on-use + dangling |
| Shared | `Shared<T>` | atomic state | aliasing + dangling (atomic) |

## Allocation sites

- **Scope arena (default).** Plain allocations inside a scope —
  params, locals, temporaries — come from the enclosing scope's arena.
  Arena memory is bulk-freed when the scope closes. Arena objects may
  NOT escape their scope — the typechecker rejects returning arena
  references or sending them up-scope, and rejects direct stores of
  parameter-derived arena-capable data into file-scope storage. This
  check reads only the stored expression's own provenance. Call results
  are not covered, so `saved = keep(v)` is not rejected when `keep`
  returns its `str` parameter (call-result retention: #403). Assigning
  a scope-backed slice
  to an outer struct field is NOT currently checked — storing one and
  accessing it after the scope closes reads freed storage.
  `new(T)` is the exception: it allocates via `rt_alloc_own` (owned
  heap), so the result is NOT scope-tracked and is NOT bulk-freed when
  the scope closes — it lives until an explicit `rt_free` (extern C
  callers, or `rt_free` through the FFI surface) or process exit; the
  code generator does not emit handle-death reclamation today.

### Implicit iteration scopes

When the checker can prove that no arena-capable value escapes a `for`
body, the lanes wrap each iteration in an implicit scope boundary.
Loop temporaries are then bulk-freed at the end of that iteration rather
than accumulating for the whole function. If escape analysis cannot
prove the body safe — a write to outer or file-scope storage, a
suspending operation, a closure capture, a spawn/select/defer, or an
unproven callee — the loop keeps the previous whole-function timing.
`scope {}` remains the explicit, stronger control.

The boundary covers the loop body. Condition expressions are evaluated
outside the per-iteration scope in the current emission, so allocations
in a condition keep loop-level lifetime; keep conditions non-allocating
when peak retention matters. Returning a value whose backing was
allocated earlier in the same iteration makes the loop fail closed to
whole-function timing rather than copying a dangling header out.

A call argument is a transfer point for this analysis: unless the callee
writes the value to outer or file-scope storage, arena-capable data
passed as an argument is assumed not to be retained after the call.
Callee result provenance is not yet interprocedural, so returning or
storing a value derived from a callee result is fail-closed where the
checker cannot prove it safe.

Set `OXL_NO_IMPLICIT_SCOPE=1` in the compiler environment to disable
implicit iteration scopes globally. The kill-switch preserves the old
retention behavior for loops and is intended as a diagnostic escape
hatch when triaging a suspected checker or emission bug. Return-time
join/drain ordering for explicit `scope {}` is independent correctness
machinery and is not disabled by the switch.

Set `OXL_LOOP_SCOPES=1` in the compiler environment to print one audit
row per loop with its verdict (`wrap`, `no-alloc`, or `bail`) and the
reason for the verdict.

During a `return` the runtime redirects the allocation cursor so
operand and defer temporaries land in the arena of the scope that
survives the drain — the parent of the outermost scope being closed —
rather than in storage the drain is about to free. An explicit
`scope {}` nested inside a return operand or `defer` evaluates while
that redirect is active: its allocations skip the inner scope's cursor
glue and land in the surviving ancestor's arena instead. The inner
scope's own reclaim is then a no-op for those blocks, so the
observable effect is retention — the memory lives as long as the
ancestor scope, not a leak.

- **Owned heap.** `own new(T)` (or the `own` keyword on an allocation)
  produces an `own T` handle valid until its owner dies. Ownership moves
  on assignment/argument/return; after a move the old handle is dead —
  reads through it are compile errors where statically visible, runtime
  traps otherwise.

`new(T)` returns zero-initialized memory — `== nil` field checks are
reliable. `new(expr)` heap-boxes a *value*: `new(E.V(...))` yields
`own E`, `new(42)` yields `own int`.

## Address stability

An `own T` handle's pointee never moves. `rt_alloc_own` placements are
fixed for the object's whole lifetime — the allocator returns a stable
address and no relocation, compaction, or rehashing step ever moves a
live `own` block. Handing an `own` pointer to a C callee (or stashing
its address) is therefore safe *for the duration of the borrow* — see
the FFI retention rule in `docs/site/language.mdx`.

A pinned object's address is released only on its death path:

| Death path | What ends the stable address |
|---|---|
| `rt_free` (extern C callers, FFI surface) | explicit free |
| `drop_elem` on an `own` field/element | owner teardown |
| Scope arena close | bulk-free of scope-lived blocks |
| Process exit | everything |

This is **not** a promise about every pointer:

- Borrowed `[]T` backings relocate on `push` — a `mut []T` that grows
  may return a different base address; never keep a pointer into one
  across a call that can grow it.
- Views (`s[lo:hi]`, `str` slices) die with their scope — the view is
  scope-lived even when the backing is heap-stable.
- Arena objects die at scope close regardless of how stable their
  address was while the scope lived.

The checked form of "a callee retains this pointer past return" is the
parked `pin` primitive — `docs/specs/2026-11-11-pin-primitive/` pre-
decides its design; until its trigger fires, retention is a contract
violation (the FFI bullet). This section only pins the guarantee that
already holds: addresses don't move *while the object is alive*.

## Borrow rules (dynamic)

1. While a `mut T` borrow is live: no other `mut` or `ref` borrow of the
   same object may activate **on the same task**. Violation →
   `TrapAliasing`. A call's `own` argument borrow is live for the whole
   call — `f(x, g(x))` where `x` is `own` and both params take
   `mut`/`ref` traps; hoist the inner call to a `let`/`:=` so the
   borrows sequence.
   (Passing a `mut`/`ref` *reference* on is a reborrow — no runtime op —
   only `own` arguments start a fresh borrow.)

   Borrows are tracked **per task**: two tasks may hold live borrows of
   one object in overlapping call windows when the calls are serialized
   by a mutex — `sync.mlock(mu); obj.method(); sync.munlock(mu)` from
   many tasks is the supported shape for mutex-guarded shared state.
   Borrow flags live outside whatever synchronization the callers
   arrange, so an object-global flag could not tell a mutex-serialized
   access from a real race; cross-task aliasing is the
   `sync`/chan model's concern, not this check's.
2. Any access through a dead handle (moved `own`, outlived arena
   reference, freed generation) → `TrapDangling`.
3. Channel `send` transfers ownership: the sent handle dies at the
   sender and revives at the receiver.
4. `Shared<T>` performs the same checks atomically; a poisoned
   `Shared<T>` (owner trapped mid-mutation) traps on next access.

## Runtime metadata

Each checked heap object carries a header:

```c
typedef struct ObjHdr {
    uint32_t gen;            // generation tag — dangling detection
    uint8_t  borrow;         // advisory last-seen mode — the borrow
                             // rules live on the borrowing task's
                             // BorrowEnt list (per-task state)
    uint8_t  arena;          // arena-owned flag
    uint8_t  poisoned;       // owner trapped mid-mutation — next access traps
    uint8_t  _pad;
    RtScope *hscope;         // owning scope for heap-fallback blocks
    struct ObjHdr *hnext;    // scope heap-list link
} ObjHdr;                    // 24 bytes on x86_64
```

Checks are emitted at borrow activation and on `ref`/`mut` call
arguments (`rt_borrow_read`/`rt_borrow_mut`). Ordinary `own`-handle
dereferences compile to raw C access today — per-dereference dangling
checks are the target contract, not yet emitted (and elidable wherever
the typechecker proves safety).

## Trap behavior

- Trap inside a `scope`: kill task, cancel siblings, unwind scope, free
  scope arena, propagate `ErrTrap` to parent scope's wait point.
- Trap outside any scope, or metadata corruption detected during unwind:
  `abort()`.
- Suppression is not implemented: `unsafe { }` parses as a plain
  scoping block today and silences nothing; there is no global build
  flag that disables runtime checks.

## Compile-time rules

- `own` handles are move-tracked statically (D2). Move sites: an `own`
  argument to an `own` parameter, `return` of an `own` result, a
  struct/enum field store (`s.f = v`, `E.V{ f: v }`), and `send(ch, v)`.
  Using a moved binding is a compile error naming it; re-binding
  (`x = new(T)`, `x := f()`) clears the mark. Deliberately *not* move
  sites: `y := x` and `y = x` between variables (the aliasing walk
  idiom `cur := head`), field reads, and `ref`/`mut` borrows — those
  stay runtime-checked. At branch joins a binding is dead when
  moved on *any* reachable fall-through path (`if`/`else`, `match`,
  `select` arms) — a union merge, since the join can't prove which
  branch ran; a move inside a branch that always diverges (returns,
  breaks) still doesn't count. A net
  move inside a `for` body is a compile error since the next iteration
  would read a moved value — re-initializing it in the same iteration
  is the fix. `mkshared` returns `shared` — a copyable atomic-cell type
  that is never move-tracked, so the same cell may be handed to many
  workers (`shared` params replace `own` for that API).
- Dropping a non-`nil` second return value (`err`) silently is a compile
  error. `_` may discard a *value*, never an error.
- `ref`/`mut` borrows may not be stored in heap objects (v0 restriction;
  keeps the escape analysis trivial). Interface-boxed `ref`/`mut`
  receivers are the load-bearing exception today — an `RtIface`
  holding a borrow pointer aliases the lender and dangles if the
  lender's scope ends (see methods.md); escape analysis for iface
  values is open work.
- Arena references may not cross a `spawn` boundary — only `own` and
  values may be sent/captured.

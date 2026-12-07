# Methods and interface dispatch (D3)

Methods are fns declared on a named type; interface-typed values are
fat `{data, vtable}` pairs dispatched through the vtable. Deliberately
shallow — structural satisfaction, no trait solving, no inheritance.

```oxl
struct Point { x: int, y: int }

fn (p Point) norm() -> int { return p.x * p.x + p.y * p.y }
fn (p mut Point) shift(dx: int, dy: int) {
    p.x = p.x + dx
    p.y = p.y + dy
}

p := Point{x: 3, y: 4}
assert(p.norm() == 25)   // receiver sugar
assert(norm(p) == 25)    // same call, free-fn shape
p.shift(1, 1)            // mut receiver writes through
```

## Declaring

`fn (r T) name(params)` — the receiver sits before the method name and
behaves as implicit first parameter. `r T`, `r own T`, `r ref T`, and
`r mut T` receivers are all allowed (`fn (r: T)` parses too). The
receiver base must be a declared struct or enum — no methods on
primitives, slices, or fn types.

The method's *declared name* is `T.name` after module qualification —
two types may share a method name, and `norm(p)` (receiver in arg
position) calls the same fn as `p.norm()`.

Receiver adaptation: `p.shift(..)` on a value `p` passes `&p`
(requires an lvalue — `f().shift(..)` is an error, bind first);
`p.norm()` on a pointer `p` dereferences for a value receiver — there is
no unary `&` expression in the syntax, the adaptation is compiler-side.

## Interfaces as types

`interface` bodies now accept method decls alongside the op vocabulary:

```oxl
interface Writer { write(s: str) -> int }

struct Upper { n: int }
fn (u Upper) write(s: str) -> int { return u.n + len(s) }

let w: Writer = Upper{n: 10}   // structural — no `implements`
assert(w.write("abc") == 13)   // vtable dispatch
```

Satisfaction is structural: a type satisfies an interface iff a
`T.name` fn exists for each declared method with matching params
(after the receiver) and return. A generic method on a non-generic
receiver qualifies too — the vtab slot pins the instantiation the
interface's declared signature implies (see Generics). Interfaces with only ops keep
their old role as generic constraints; interfaces with methods are
additionally *types*.

An interface value is an `RtIface { void *data, void **vtab }` pair.
Value impls are boxed into escaping heap storage
(`rt_alloc_own`) so the data outlives the stack slot and the
creating scope (mut receivers write through the box); the box
follows `own` release discipline; pointer impls (`own`/`ref`/`mut`)
hand the pointer over directly. `w == nil` compares the data pointer;
comparing two non-nil ifaces is a compile error.

A boxed `ref`/`mut` impl aliases the lender's object — no copy is
made and no borrow is recorded (iface dispatch bypasses the borrow
ledger). The lender must outlive every use of the interface value:
`buf.asreader()` where `buf` is a stack local dangles once that
scope ends, and no runtime check catches it. `asreader`/`aswriter`-
style adapters are sound only while the adapted value outlives the
boxed interface — the same unchecked-escape class as the ownership
v0 restriction below.

Interface-to-interface assignment rewraps when the source covers the
target (the thunk forwards through the source vtab). `nil` assigns to
any interface.

## Generics

A method-declaring interface works as a constraint — `fn f[T Writer](v: T)`
may call `v.write(..)`, monomorphizing to the concrete `T.write` per
instantiation. A generic *method* on a non-generic receiver
(`fn (s Stack) push[T](v: T)`) satisfies interfaces too: the vtab slot
pins the instantiation the interface's declared signature implies.
Generic receivers (`fn (s Stack[T]) ...`) are not parsed in v0.2 —
structs are not generic.

## Limits (v0.2)

- **Interface methods suspend only when declared `susp`** — `susp` is a
  contextual marker inside `interface {}` bodies:

  ```oxl
  interface Handler { susp route(method: str, path: str, body: str) -> Resp }
  ```

  A `susp`-declared slot carries a `RtSuspDesc` descriptor
  (`{poll, make, res_off}`) instead of a bare thunk, so a call through
  the interface allocates the impl's task frame and drives it like any
  other susp call. Satisfaction:

  | iface method | impl method | result |
  |---|---|---|
  | `susp` | susp | real susp dispatch via descriptor |
  | `susp` | sync | ready-shim frame — sync impls still satisfy |
  | non-`susp` | sync | plain thunk |
  | non-`susp` | susp | compile error — signature mismatch |

  A susp impl matched to a non-`susp` iface method stays a compile
  error naming the claiming interface. Calling a `susp`-declared method
  through an interface value makes the caller susp by *declaration*,
  even when the dynamic impl turns out synchronous. `spawn`/`goin` on a
  susp vtable call is rejected — wrap it in a susp fn and spawn that
  (`spawnBlocking` of a susp fn, e.g. `http.serve`'s `route_serve`, is
  the supported shape: the parking task holds only its own
  blocking-pool thread).
  Methods no interface can dispatch — e.g. `http.Client.get` — may
  suspend normally without any marker.
- No associated types, no interface generics, no embedding; structs
  aren't generic, so only *method* ty params pin through a vtab slot.
- A fn-valued struct field `x.m` shadows a method `m` — `x.m()` calls
  the field.
- Generic instantiation of suspend-capable functions is queued per
  call site on both pipelines; a susp method on a generic receiver is
  not parsed (structs aren't generic — see above).

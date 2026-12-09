// Probe for oxl#321 — rt.mjs lane. A frame task parked inside an
// INNER scope (fr.cur_scope deeper than t.scope), cancelled-after-
// start, whose drain-time defer traps: the trap marks only from
// t.scope up, so task_release_frame must still walk fr.cur_scope to
// orphan the inner chain. Drives the real drain()/settle_skipped path
// through rt_run_root (external task — the flag-keeping arm).

import * as rt from '../../runtime/rt.mjs'

const log = []
const base = rt.rt_scope_make()
rt.rt_scope_enter(base)

let inner = null
let cinner = null // child frame's inner scope (oxl#325)
let rinner = null // iface-rewrap callee's own scope, on _w.inner (oxl#325)
let dinner = null // scope on a .child spine hanging off the .inner callee
const ch = rt.rt_mkchan(0)

const poll = (fr, t) => {
  const saved = rt.rt_scope_current()
  rt.rt_scope_set(fr.cur_scope)
  if (fr.state === 0) {
    fr.state = 1
    inner = rt.rt_scope_make()
    rt.rt_scope_enter(inner)          // parent = base, owner = t
    // oxl#325: a linked susp-call child frame parked in ITS own inner
    // scope — cinner's parent is the parent's inner scope, so the
    // child's chain tops at a scope the parent walk marks. Before the
    // per-child walk, cinner stayed cancel-only and never drained.
    cinner = rt.rt_scope_make()
    rt.rt_scope_enter(cinner)
    // iface-rewrap shape (js.oxl susp rewrap): the caller's fr.child is
    // a wrapper _w whose REAL callee frame hangs on .inner — a plain
    // .child-only walk would truncate at _w and never reach rinner.
    const _w = { cur_scope: rt.rt_scope_current(), state: 0 }
    fr.child = _w
    rinner = rt.rt_scope_make()
    rt.rt_scope_enter(rinner)         // parent = cinner, owner = t
    _w.inner = { cur_scope: rinner, state: 0, child: null }
    // and the .inner callee's own nested susp child (dinner off the
    // spine past the .inner hop — the walk must keep descending)
    dinner = rt.rt_scope_make()
    rt.rt_scope_enter(dinner)         // parent = rinner, owner = t
    _w.inner.child = { cur_scope: dinner, state: 0, child: null }
    rt.rt_scope_set(inner)            // back to the parent's innermost
    rt.rt_defer_push(() => log.push('marker'))
    rt.rt_defer_push(() => rt.rt_trap(9n)) // LIFO: trap fires first
    const r = rt.rt_recv_poll(ch, t)  // parks on ch + base.parked
    fr.cur_scope = rt.rt_scope_current()
    rt.rt_scope_set(saved)
    return r
  }
  fr.cur_scope = rt.rt_scope_current()
  rt.rt_scope_set(saved)
  return rt.RT_READY
}

const fr = rt.rt_task_new(poll)       // t.scope = base (current)
const done = rt.rt_run_root(fr)       // external task → drain() drives it

await new Promise((r) => setTimeout(r, 0)) // let it poll + park
if (inner === null) { console.log('FAIL: task never parked'); process.exit(1) }
rt.rt_scope_cancel(base)              // cancel + wake + tree-cancel
const rc = await done                 // settle completes (defer trap caught)

const checks = [
  ['marker defer ran after drain-trap', log.includes('marker')],
  ['inner orphan-marked', inner.orphan === 1],
  ['inner torn down (pending==0)', inner.dead === 1],
  ['child-frame inner orphan-marked (oxl#325)', cinner !== null && cinner.orphan === 1],
  ['child-frame inner torn down', cinner !== null && cinner.dead === 1],
  ['rewrap .inner-frame scope orphan-marked', rinner !== null && rinner.orphan === 1],
  ['rewrap .inner-frame scope torn down', rinner !== null && rinner.dead === 1],
  ['.inner-callee child spine orphan-marked', dinner !== null && dinner.orphan === 1],
  ['.inner-callee child spine torn down', dinner !== null && dinner.dead === 1],
  ['external settle returns trapped', rc === 1],
]
let ok = true
for (const [name, pass] of checks) {
  console.log((pass ? 'ok   ' : 'FAIL ') + name)
  if (!pass) ok = false
}
console.log(ok ? 'probe_321.mjs: PASS' : 'probe_321.mjs: FAIL')
process.exit(ok ? 0 : 1)

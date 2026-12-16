# WI-0049 discovery — native susp frames (fork-6 carve closure)

Carved out of WI-0045 (P2) per ADR-0031: the native lane answers
susp-using programs with a loud diagnostic, never wrong code. This WI
removes the carve by implementing the susp surface end to end.

## What already exists (WI-0045 delivered)

- **LIR ops are defined and lowered.** `lir.oxl`: `k_deferp=18`,
  `k_deferr=19`, `k_frame=20`, `k_clos=21` with dump formats; the
  verifier (`native.oxl`) already asserts `deferp` callee presence.
- **Lowering emits the ops for plain fns**:
  - `lstmt_defer` (`lower.oxl:3980`) builds `k_deferp` plans with
    full callee classification — direct `o.s` symbol, iface indirect
    `o.a`, builtin `rt_*` specialization via `lrt_bname`, sret slots
    for `itoa`/`itoh`; unsupported builtins diag loudly.
  - `k_deferr` drain pairing in the fn epilogue path
    (`lower.oxl:4120-4187`) — paired `deferr` ops emitted per exit.
  - `lexpr_frame`/`lexpr_goin` (`lower.oxl:1400-1427`) emit `k_frame`
    for `spawn`/`go`/`goin` task creation.
  - `k_clos` at `lower.oxl:3275` for closure capture.
- **Regalloc already knows the ops** — `regalloc.oxl:214` excludes
  deferp/deferr/clos/copy/frame from interval binding.
- **Encoder carve is the only gate** — `x86/enc.oxl:1696-1712` emits
  `ud2` + deduped `fork-6 carve: <fn> uses susp op k<n>` diag; a
  second pass at `enc.oxl:2164-2191` tags fns whose bodies were
  skipped so the carve still lands on `img.diags`.
- **Corpus accounting**: `tests/native_carve.txt` lists 109 corpus
  files whose native encode currently trips the carve; the run.sh
  lane gate treats an unlisted file emitting a fork-6 diag as a
  regression. Regeneration procedure is in the file header.

## What's missing (the actual work)

- **Susp fn bodies are not lowered.** `lfn` sets `lx.f.susp=1` and
  `lower.oxl:4334-4343` diags "susp fn body unsupported — frame
  lowering is P2", emitting a marker `k_frame "decl"` op then
  dropping the body. So WI-0049 is not just encoding: it needs the
  poll-machine lowering (resume dispatch, frame-resident locals,
  park/resume at susp-call sites) that produces encodable LIR.
- **Susp call sites in callers diag today**: `lower.oxl:2238-2241` —
  "call to susp fn unsupported — frame lowering is P2".
- **Susp methods in iface vtabs trap** (`lower.oxl:4583-4584`):
  entries stay uncallable until susp dispatch lands.
- **Encoder cases for all four op kinds** plus `k_swt` (switch —
  needed by the resume dispatch and possibly already encodable;
  verify before scoping).

## Semantic contract of record (must match rt.c)

- `RtPoll poll(RtFrame*, RtTask*) -> int` returning
  `RT_READY`/`RT_PENDING`/`RT_CANCEL` (rt.c:243 typedef).
- `rt_task_new(poll, frame_bytes)` / `rt_task_new_in(scope, poll,
  frame_bytes)` (rt.c:1170/1187) — `k_frame` ops' `spawn`/`go`/
  `goin` lower to these.
- Executor loop drives `t->poll(t->frame, t)` until not PENDING
  (rt.c:897/1095/1247); `RT_CANCEL` propagates to joiners
  (rt.c:1336-1346 region).
- C lane reference implementation: `o_frm_<qn>` frame struct +
  `o_poll_<qn>` poll fn per susp inst (codegen.oxl:3927-3932,
  4721-4768); `RtSuspDesc` vtab descriptors for susp methods
  (codegen.oxl:199/267/4800-4814). The frame carries suspended
  locals + child-frame slot + defer drain table.

## Defer semantics worth pinning in spec

- C lane: defers drain LIFO at fn exit; in susp fns they drain when
  the *frame* completes/cancels. `k_deferp` = park a planned call
  (callee + captured args at plan time); `k_deferr` = run the drain.
- Arg evaluation timing: defer args evaluate at `defer` statement
  (plan time), not drain time — the C lane captures values into the
  drain record.

## Related records

- ADR-0027 (native lane direction), ADR-0029 (LIR/regalloc),
  ADR-0030 (x86+ELF), **ADR-0031 (carve + verify_lir contract)**.
- WI-0043 spec.md §Suspension: "frame+poll contract driven by rt.c's
  executor unchanged; no second executor model" — binding.
- WI-0045 implementation log (archived) — carve rationale, dead-dst
  handling, sret/aux conventions.
- `context/references/native-backend-recon.md` §Reuse surface.
- standards: `context/standards/language-principles.md`;
  test conventions ADR-0023 (sect markers + budgets).

## Open questions for brainstorm

- Split order: `clos` (closures, self-contained) vs `deferp/deferr`
  (plain-fn drains) vs susp poll machines (the big piece) — one WI
  landing all, or staged sub-deliverables with carve-list deltas as
  the gate.
- Resume dispatch shape: entry-switch on a frame state field vs
  computed block-pointer table; must stay inside `verify_lir` rules.
- Whether susp fn lowering reuses the existing `LirFn.susp` marker +
  slot mechanism or needs a second LirFn per poll entry (mirror of
  C lane's separate `o_poll_*` fn).

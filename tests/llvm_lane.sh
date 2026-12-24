sect "llvm lane (l1)"
# the emitted .ll + the rt.h-offset shim must agree on every boundary
# type — a drifted %OxlStr/%RtSlice/%RtFnv/%RtIface decl turns the
# shim's reads to garbage. Gated on clang (the lane's only consumer).
# Windows: `clang` on the runner is MSVC-target — it links only the
# msvcrt/kernel32 defaults, so rt.c's advapi32 (security attrs) and
# shell32 (CommandLineToArgvW) callers need explicit libs MinGW gcc
# would add itself.
if command -v clang >/dev/null 2>&1; then
    abilibs=""
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) abilibs="-ladvapi32 -lshell32" ;;
    esac
    # pin the emit-side ABI guess: a stale OXL_LLVM_ABI in the env
    # would spell the wrong boundary while the shim below is always
    # the host build
    OXL_LLVM_ABI= "$CGENEXE" --emit llvm tests/llvm_abi_check.oxl > "$scratch/abi.ll" || { echo "FAIL llvm emit"; exit 1; }
    echo "  llvm abi: emitted"
    clang -O0 $THREAD_FLAG -Iruntime "$scratch/abi.ll" tests/llvm_abi_shim.c runtime/rt.c $abilibs -o "$scratch/abi_check$EXE" || { echo "FAIL llvm abi cc"; exit 1; }
    echo "  llvm abi: built"
    out=$("$scratch/abi_check$EXE" 2>&1) || {
        rc=$?
        echo "FAIL llvm abi run rc=$rc"
        printf '%s\n' "$out"
        # on a segfault, dump the backtrace — x86_64 can't reproduce
        if command -v lldb >/dev/null 2>&1; then
            lldb -b -o run -o "bt all" -o quit -- "$scratch/abi_check$EXE" 2>&1 | tail -50
        fi
        exit 1
    }
    grep -q "llvm_abi_check ok" <<<"$out" || { echo "FAIL llvm abi: $out"; exit 1; }
    echo "  llvm abi: ok"
    # loop-scope emission has a deliberate LLVM-lane gate too: the IR
    # must call the iteration boundary when enabled and omit even the
    # declaration under the kill-switch.
    "$OXL" build tests/lscope_runtime.oxl -o "$scratch/lscope-llvm$EXE" --target llvm --emit-llvm >/dev/null 2>&1 || { echo "FAIL llvm lscope emit build"; exit 1; }
    grep -q 'call void @rt_scope_enter_iter' "$scratch/lscope-llvm$EXE.ll" || { echo "FAIL llvm lscope: missing enter_iter"; exit 1; }
    OXL_NO_IMPLICIT_SCOPE=1 "$OXL" build tests/lscope_runtime.oxl -o "$scratch/lscope-llvm-no$EXE" --target llvm --emit-llvm >/dev/null 2>&1 || { echo "FAIL llvm lscope kill-switch build"; exit 1; }
    if grep -q 'rt_scope_enter_iter' "$scratch/lscope-llvm-no$EXE.ll"; then
        echo "FAIL llvm lscope kill-switch: enter_iter still emitted"; exit 1
    fi
    echo "  llvm lscope emission: ok"
else
    echo "  clang not found — skipping llvm abi probe"
fi

# fixture + success-marker table shared by the L2 (manual --emit llvm
# + clang) and L3 (driver --target llvm) gates — add a conformance
# file once and both lanes pick it up; a missing marker case is a
# suite bug, not a silent pass
LLVM_FIXTURES="conc_ping conc_scale select select_fair chan_own chanbuf chanbuf_close scope_exit orphan_join defer_order pairfwd susp_closure zero_str match methods fnval d5_qual stdmods_test susp_ownarg spawn_forms spawn_extern recv_narrow select_shadow susp_guard iface_susp iface_susp_shim iface_susp_pair iface_susp_nested iface_susp_rewrap iface_susp_prop iface_susp_convdest iface_susp_cancel iface_susp_ownarg vtab_fn closure_mcall closure_fnfield closure_shadow shadow_type shadow_callee shadow_probe lscope_retscopechan framesusp"
llvm_fixture_marker() {
    case "$1" in
        conc_ping)      marker='bounces=' ;;
        conc_scale)     marker='done' ;;
        select)         marker='select done' ;;
        select_fair)    marker='select fair ok' ;;
        chan_own)       marker='chan_own done' ;;
        chanbuf)        marker='chanbuf done' ;;
        chanbuf_close)  marker='chanbuf close ok' ;;
        scope_exit)     marker='scope-exit ok' ;;
        orphan_join)    marker='orphan-join ok' ;;
        defer_order)    marker='defer order ok' ;;
        pairfwd)        marker='pairfwd ok' ;;
        match)          marker='match ok' ;;
        methods)        marker='methods ok' ;;
        fnval)          marker='fnval ok' ;;
        d5_qual)        marker='d5 qual ok' ;;
        stdmods_test)   marker='done' ;;
        susp_closure)   marker='susp closure ok' ;;
        closure_mcall)  marker='closure mcall ok' ;;
        closure_fnfield) marker='closure fnfield ok' ;;
        closure_shadow) marker='closure shadow ok' ;;
        shadow_type)    marker='shadow type ok' ;;
        shadow_callee)  marker='shadow callee ok' ;;
        shadow_probe)   marker='shadow probe ok' ;;
        zero_str)       marker='zero str ok' ;;
        susp_ownarg)    marker='susp ownarg ok' ;;
        spawn_forms)    marker='spawn forms ok' ;;
        spawn_extern)   marker='spawn extern ok' ;;
        recv_narrow)    marker='recv narrow ok' ;;
        select_shadow)  marker='select shadow ok' ;;
        susp_guard)     marker='susp guard ok' ;;
        iface_susp)         marker='iface susp ok' ;;
        iface_susp_shim)    marker='iface susp shim ok' ;;
        iface_susp_pair)    marker='iface susp pair ok' ;;
        iface_susp_nested)  marker='iface susp nested ok' ;;
        iface_susp_rewrap)  marker='iface susp rewrap ok' ;;
        iface_susp_prop)    marker='iface susp prop ok' ;;
        iface_susp_convdest) marker='iface susp convdest ok' ;;
        iface_susp_cancel)  marker='iface susp cancel ok' ;;
        iface_susp_ownarg)  marker='iface susp ownarg ok' ;;
        vtab_fn)            marker='vtab fn ok' ;;
        lscope_retscopechan) marker='^7$' ;;
        framesusp)      marker='^17$' ;;
        *)                  marker='' ;;
    esac
}

llvm_fixture_src() {
    case "$1" in
        framesusp) printf '%s' 'tests/testdata/lscope/framesusp.oxl' ;;
        *)         printf '%s' "tests/$1.oxl" ;;
    esac
}

sect "llvm lane (l2)"
# L2 conformance gate: the concurrency whitelist plus the non-conc
# corpus through the manual `--emit llvm` path — codegen emits .ll,
# clang compiles it against rt.c, each file's success marker is
# grepped (the js lane's marker table). Trap-expectation files
# (select_cancel/cancel_join) must print `escaped top scope` and exit
# non-zero — the native lane's abort shape. Same runtime, same
# observable behavior, IR instead of C.
if command -v clang >/dev/null 2>&1; then
    llibs="$THREAD_FLAG"
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) llibs="-ladvapi32 -lshell32" ;;
    esac
    l2_one() {
        local f="$1" marker out
        llvm_fixture_marker "$f"
        [ -n "$marker" ] || { echo "FAIL llvm lane $f: no marker in the shared table"; return 1; }
        "$CGENEXE" --emit llvm "$(llvm_fixture_src "$f")" > "$scratch/$f.ll" || { echo "FAIL llvm lane $f: emit"; return 1; }
        clang -O0 -Iruntime "$scratch/$f.ll" runtime/rt.c $llibs -o "$scratch/$f$EXE" || { echo "FAIL llvm lane $f: cc"; return 1; }
        out=$(with_timeout 60 "$scratch/$f$EXE" 2>&1) || { echo "FAIL llvm lane $f: $out"; return 1; }
        grep -q "$marker" <<<"$out" || { echo "FAIL llvm lane $f marker '$marker': $out"; return 1; }
        echo "  llvm l2: $f ok"
    }
    for f in $LLVM_FIXTURES; do
        par "l2-$f" l2_one "$f"
    done
    par_join "llvm l2" || exit 1
    l2_trap() {
        local f="$1" rc out
        shift
        "$CGENEXE" --emit llvm "tests/$f.oxl" > "$scratch/$f.ll" || { echo "FAIL llvm lane $f: emit"; return 1; }
        clang -O0 -Iruntime "$scratch/$f.ll" runtime/rt.c $llibs -o "$scratch/$f$EXE" || { echo "FAIL llvm lane $f: cc"; return 1; }
        rc=0
        out=$(with_timeout 30 "$scratch/$f$EXE" 2>&1) || rc=$?
        # 124 is the watchdog's hang sentinel, not a trap — count it as
        # a hang like the native probes do, not a passing trap exit
        if [ "$rc" -eq 0 ] || [ "$rc" -eq 124 ]; then
            echo "FAIL llvm lane $f: expected trap exit, got rc=$rc"; return 1
        fi
        grep -q 'escaped top scope' <<<"$out" || { echo "FAIL llvm lane $f: trap line: $out"; return 1; }
        local m
        for m in "$@"; do
            grep -q "$m" <<<"$out" || { echo "FAIL llvm lane $f marker '$m': $out"; return 1; }
        done
        echo "  llvm l2: $f ok"
    }
    for f in select_cancel cancel_join; do
        par "l2t-$f" l2_trap "$f"
    done
    par "l2t-defer_trap" l2_trap defer_trap 'post-trap defer ran' 'post-cancel defer ran' 'post-cancel caller defer ran' 'callee-scope task drained' 'child-frame scope joined' 'main drained'
    par_join "llvm l2 traps" || exit 1
else
    echo "  (skipped: clang not installed)"
fi

sect "llvm lane (l3)"
# L3 driver gate: the L1+L2 whitelist through the product driver's own
# `--target llvm` — compile_res picks emit_llvm, emit_and_llvm drives
# clang on out.ll+rt.c in one shot, run execs the produced native
# binary directly (no launcher — unlike the js lane's node). The
# _test corpus goes through `test --target llvm`, the trap files
# through `build --target llvm` + exec, and the flag surface probes
# --emit-llvm (out.ll kept beside -o, triple-neutral), the
# --triple/--emit-llvm/--html wrong-lane rejections, a host --triple
# passthrough, and pick_clang's named floor error under a stale
# LANG_CLANG. Gated on clang like the node gate — a runner without it
# skips with the reason spelled out.
if command -v clang >/dev/null 2>&1; then
    l3_one() {
        local f="$1" marker out
        llvm_fixture_marker "$f"
        [ -n "$marker" ] || { echo "FAIL llvm l3 $f: no marker in the shared table"; return 1; }
        out=$(with_timeout 180 "$OXL" run --target llvm "$(llvm_fixture_src "$f")" 2>&1) || { echo "FAIL llvm l3 $f: $out"; return 1; }
        grep -q "$marker" <<<"$out" || { echo "FAIL llvm l3 $f marker '$marker': $out"; return 1; }
        echo "  llvm l3 run: $f ok"
    }
    for f in $LLVM_FIXTURES; do
        par "l3-$f" l3_one "$f"
    done
    par_join "llvm l3 run" || exit 1
    # the _test corpus through `test --target llvm` — the testm=1
    # wrappers (dynamic RtScope allocas) through the same driver path.
    # Output goes to a file, not $( ) — a capture pipe whose write end a
    # spawned grandchild inherits can't hold the substitution open past
    # the watchdog, and on timeout the survivors report themselves
    l3_test() {
        local f="$1" lf="$scratch/l3test-$1.out"
        if ! with_timeout 180 "$OXL" test --target llvm "tests/$f.oxl" >"$lf" 2>&1; then
            echo "FAIL llvm l3 test $f:"
            cat "$lf"
            ps -axo pid,ppid,pgid,stat,etime,command 2>/dev/null | head -50
            return 1
        fi
        grep -q ' \.\.\. ok' "$lf" || { echo "FAIL llvm l3 test $f:"; cat "$lf"; return 1; }
        echo "  llvm l3 test: $f ok"
    }
    for f in stdlib_test float_test regexp_test util_test enc_test image_test; do
        par "l3t-$f" l3_test "$f"
    done
    par_join "llvm l3 test" || exit 1
    # trap files through build + exec — the produced native binary
    # must carry the abort shape itself
    l3_trap() {
        local f="$1" rc out
        shift
        "$OXL" build --target llvm "tests/$f.oxl" -o "$scratch/$f-l3$EXE" || { echo "FAIL llvm l3 $f: build"; return 1; }
        rc=0
        out=$(with_timeout 30 "$scratch/$f-l3$EXE" 2>&1) || rc=$?
        # same as the native probes: 124 is the watchdog's hang
        # sentinel — a hang is a fail, not a trap exit
        if [ "$rc" -eq 0 ] || [ "$rc" -eq 124 ]; then
            echo "FAIL llvm l3 $f: expected trap exit, got rc=$rc"; return 1
        fi
        grep -q 'escaped top scope' <<<"$out" || { echo "FAIL llvm l3 $f: trap line: $out"; return 1; }
        local m
        for m in "$@"; do
            grep -q "$m" <<<"$out" || { echo "FAIL llvm l3 $f marker '$m': $out"; return 1; }
        done
        echo "  llvm l3: $f ok"
    }
    for f in select_cancel cancel_join; do
        par "l3x-$f" l3_trap "$f"
    done
    par "l3x-defer_trap" l3_trap defer_trap 'post-trap defer ran' 'post-cancel defer ran' 'post-cancel caller defer ran' 'callee-scope task drained' 'child-frame scope joined' 'main drained'
    par_join "llvm l3 traps" || exit 1
    # --emit-llvm keeps <out>.ll beside the binary — and the kept IR
    # must stay triple-neutral (no `target triple`/`datalayout` lines:
    # clang supplies both from -target, an emitted triple would
    # override the --triple passthrough)
    "$OXL" build --target llvm tests/select.oxl -o "$scratch/el$EXE" || { echo "FAIL llvm l3 build"; exit 1; }
    [ ! -f "$scratch/el$EXE.ll" ] || { echo "FAIL llvm l3: .ll kept without --emit-llvm"; exit 1; }
    "$OXL" build --target llvm --emit-llvm tests/select.oxl -o "$scratch/el$EXE" || { echo "FAIL llvm l3 --emit-llvm build"; exit 1; }
    [ -f "$scratch/el$EXE.ll" ] || { echo "FAIL llvm l3: --emit-llvm kept no .ll"; exit 1; }
    grep -qE '^target (triple|datalayout)' "$scratch/el$EXE.ll" && { echo "FAIL llvm l3: .ll not triple-neutral"; exit 1; }
    # a second --emit-llvm build to a different -o lands its own .ll
    # (the fixed out.ll name used to overwrite across builds)
    "$OXL" build --target llvm --emit-llvm tests/select.oxl -o "$scratch/el2$EXE" || { echo "FAIL llvm l3 --emit-llvm second build"; exit 1; }
    [ -f "$scratch/el2$EXE.ll" ] || { echo "FAIL llvm l3: second build kept no .ll"; exit 1; }
    # --triple passthrough: the lane's own reach claim is the local
    # clang's configured reach — smoke the flag with the host triple
    # (cross sysroots are the runner's clang's problem)
    host_triple=$(clang -print-target-triple 2>/dev/null || true)
    if [ -n "$host_triple" ]; then
        "$OXL" build --target llvm --triple "$host_triple" tests/select.oxl -o "$scratch/tr$EXE" || { echo "FAIL llvm l3 --triple host: build"; exit 1; }
        out=$(with_timeout 30 "$scratch/tr$EXE") || { echo "FAIL llvm l3 --triple host: run"; exit 1; }
        grep -q 'select done' <<<"$out" || { echo "FAIL llvm l3 --triple host: $out"; exit 1; }
        # the triple must reach the SELECTED clang's argv — a dropped
        # -target compiles for the compiler's default while the ABI
        # spelling targets --triple. A LANG_CLANG spy logs every argv
        # and delegates to the real clang; POSIX-only like the floor
        # probe (CreateProcess can't exec a shell script)
        case "$(uname -s)" in
            MINGW*|MSYS*|CYGWIN*) ;;
            *)
                cat > "$scratch/clangspy" <<EOF
#!/bin/sh
echo "\$@" >> "$scratch/clangspy.args"
for a in "\$@"; do
    if [ "\$a" = "--version" ]; then
        echo "clang version 17.0.0 (spy)"
        exit 0
    fi
done
exec clang "\$@"
EOF
                chmod +x "$scratch/clangspy"
                : > "$scratch/clangspy.args"
                out=$(LANG_CLANG="$scratch/clangspy" "$OXL" build --target llvm --triple "$host_triple" tests/select.oxl -o "$scratch/tr2$EXE" 2>&1) || { echo "FAIL llvm l3 --triple spy build: $out"; exit 1; }
                # the link invocation (the argv carrying -o) must spell
                # -target with the resolved triple
                awk -v t="$host_triple" 'index($0, "-o ") && index($0, "-target " t) {ok=1} END{exit !ok}' "$scratch/clangspy.args" || { echo "FAIL llvm l3 --triple: selected clang got no -target: $(cat "$scratch/clangspy.args")"; exit 1; }
                out=$(with_timeout 30 "$scratch/tr2$EXE") || { echo "FAIL llvm l3 --triple spy: run"; exit 1; }
                grep -q 'select done' <<<"$out" || { echo "FAIL llvm l3 --triple spy: $out"; exit 1; }
                # feature detection keys off live @sym refs, not string
                # data — printing "rt_sqlite_open" et al must not flip
                # OXL_SQLITE/OXL_NET/OXL_CRYPTO in the clang argv
                cat > "$scratch/strsqlite.oxl" <<'EOF'
package main
fn main() {
    println("rt_sqlite_open rt_sock_connect rt_csrand rt_m_sin")
}
EOF
                : > "$scratch/clangspy.args"
                out=$(LANG_CLANG="$scratch/clangspy" "$OXL" build --target llvm "$scratch/strsqlite.oxl" -o "$scratch/strsqlite$EXE" 2>&1) || { echo "FAIL llvm l3 strsqlite build: $out"; exit 1; }
                if grep -qE -- '-DOXL_(SQLITE|NET|CRYPTO|MATH)|-lsqlite3|-lws2_32|-lbcrypt' "$scratch/clangspy.args"; then
                    echo "FAIL llvm l3: string constant flipped a feature flag: $(cat "$scratch/clangspy.args")"; exit 1
                fi
                out=$(with_timeout 30 "$scratch/strsqlite$EXE") || { echo "FAIL llvm l3 strsqlite: run"; exit 1; }
                grep -q 'rt_sqlite_open' <<<"$out" || { echo "FAIL llvm l3 strsqlite: $out"; exit 1; }
                ;;
        esac
    fi
    # malformed --triple forms are usage errors — an empty, missing,
    # or flag-shaped value must not silently mean "build for host",
    # while a --triple past `--` is the child's own argv
    out=$("$OXL" build --target llvm tests/select.oxl --triple -o "$scratch/x" 2>&1) && { echo "FAIL llvm l3: flag-valued --triple accepted"; exit 1; }
    grep -q -- '--triple needs a target triple' <<<"$out" || { echo "FAIL llvm l3 --triple flag-value msg: $out"; exit 1; }
    out=$("$OXL" build --target llvm tests/select.oxl --triple= -o "$scratch/x" 2>&1) && { echo "FAIL llvm l3: --triple= accepted"; exit 1; }
    grep -q -- '--triple needs a target triple' <<<"$out" || { echo "FAIL llvm l3 --triple= msg: $out"; exit 1; }
    out=$("$OXL" build --target llvm tests/select.oxl -o "$scratch/x" --triple 2>&1) && { echo "FAIL llvm l3: valueless --triple accepted"; exit 1; }
    grep -q -- '--triple needs a target triple' <<<"$out" || { echo "FAIL llvm l3 --triple missing msg: $out"; exit 1; }
    # llvm_gate: box/errors.as fold to descriptor machinery with no
    # LLVM lowering — a clear diagnostic, not an @box call dying at
    # the IR parse
    out=$("$OXL" build tests/errors_as.oxl --target llvm -o "$scratch/x" 2>&1) && { echo "FAIL llvm l3: box accepted"; exit 1; }
    grep -q 'not supported under --target llvm' <<<"$out" || { echo "FAIL llvm l3 box msg: $out"; exit 1; }
    echo "  llvm l3: gate probes ok"
    # a --triple past `--` is the child's own argv — the driver's
    # malformed-value scan and flag_value both stop at the boundary
    out=$("$OXL" run tests/child_args.oxl -- --triple x86_64-pc-win32-msvc 2>&1) || { echo "FAIL child -- args: $out"; exit 1; }
    grep -q 'x86_64-pc-win32-msvc' <<<"$out" || { echo "FAIL llvm l3: -- ate the child's --triple: $out"; exit 1; }
    echo "  llvm l3: child -- boundary ok"
    # wrong-lane flag rejections — errors, not warnings
    out=$("$OXL" build tests/select.oxl --triple x -o "$scratch/x" 2>&1) && { echo "FAIL llvm l3: --triple accepted on native"; exit 1; }
    grep -q -- '--triple needs' <<<"$out" || { echo "FAIL llvm l3 --triple msg: $out"; exit 1; }
    out=$("$OXL" build tests/select.oxl --target js --triple x -o "$scratch/x" 2>&1) && { echo "FAIL llvm l3: --triple accepted on js"; exit 1; }
    out=$("$OXL" build tests/select.oxl --emit-llvm -o "$scratch/x" 2>&1) && { echo "FAIL llvm l3: --emit-llvm accepted on native"; exit 1; }
    grep -q -- '--emit-llvm needs' <<<"$out" || { echo "FAIL llvm l3 --emit-llvm off-lane msg: $out"; exit 1; }
    out=$("$OXL" run tests/select.oxl --target llvm --emit-llvm 2>&1) && { echo "FAIL llvm l3: --emit-llvm accepted on run"; exit 1; }
    grep -q -- "only applies to" <<<"$out" || { echo "FAIL llvm l3 --emit-llvm scope msg: $out"; exit 1; }
    out=$("$OXL" build tests/select.oxl --target llvm --html -o "$scratch/x" 2>&1) && { echo "FAIL llvm l3: --html accepted on llvm"; exit 1; }
    out=$("$OXL" build tests/select.oxl --target bogus -o "$scratch/x" 2>&1) && { echo "FAIL llvm l3: bogus --target accepted"; exit 1; }
    grep -q 'native, js, or llvm' <<<"$out" || { echo "FAIL llvm l3 --target msg: $out"; exit 1; }
    echo "  llvm l3: flag surface ok"
    # pick_clang's named floor error — a stale LANG_CLANG fails fast
    # rather than dying on an IR parse error. POSIX-only: the probe is
    # a shell script, which CreateProcess can't exec on Windows (the
    # version-parse logic itself is platform-neutral)
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) ;;
        *)
            printf '#!/bin/sh\necho "clang version 14.0.0 (stale)"\n' > "$scratch/clang14"
            chmod +x "$scratch/clang14"
            out=$(LANG_CLANG="$scratch/clang14" "$OXL" build tests/select.oxl --target llvm -o "$scratch/x" 2>&1) && { echo "FAIL llvm l3: stale clang accepted"; exit 1; }
            grep -q 'clang >= 15' <<<"$out" || { echo "FAIL llvm l3 floor msg: $out"; exit 1; }
            echo "  llvm l3: toolchain floor ok"
            ;;
    esac
else
    echo "  (skipped: clang not installed — the lane's only consumer)"
fi

sect "llvm lane (l4)"
# L4 gate: the lane's own fixpoint + cross-lane output parity, plus
# the implicit coverage claim — the llvm lane compiles the *whole*
# toolchain (cmd/oxl + bootstrap/* end-to-end under --target llvm).
#
# IR fixpoint (ADR-0006 one lane over): the C-lane-built product
# driver emits drv1.ll for the driver sources; the same driver
# rebuilt *via --target llvm* (target/oxl-llvm — an in-repo path so
# its exe-walk finds std/ and runtime/) then compiles the codegen
# *through its own llvm lane* and the llvm-built codegen emits
# drv2.ll; the two must be byte-identical. The C-text fixpoint above
# stays the shared regression guard — this is the lane's own
# determinism claim, exercised by llvm-compiled codegen code.
#
# Cross-lane parity: llvm_abi_check plus the conformance whitelist
# are built through BOTH lanes (manual codegen emit + cc/clang, and
# the product driver's --target llvm path is exercised by l3 already)
# and their program output diffed — same runtime, same observable
# behavior, IR instead of C. Where the native build needs the ABI
# shim, tests/llvm_abi_shim.c rides along on both compile lines.
if command -v clang >/dev/null 2>&1; then
    l4libs="$THREAD_FLAG"
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) l4libs="-ladvapi32 -lshell32" ;;
    esac
    "$CGENEXE" --emit llvm cmd/oxl > "$scratch/drv1.ll" || { echo "FAIL llvm l4: drv1 emit"; exit 1; }
    echo "  llvm l4: drv1.ll emitted ($(wc -l < "$scratch/drv1.ll") lines)"
    "$OXL" build cmd/oxl --target llvm -o "target/oxl-llvm$EXE" || { echo "FAIL llvm l4: driver build --target llvm"; exit 1; }
    LLVMOXL="$PWD/target/oxl-llvm$EXE"
    echo "  llvm l4: toolchain compiled end-to-end under --target llvm"
    "$LLVMOXL" run --target llvm bootstrap/cmd/codegen -- --emit llvm cmd/oxl > "$scratch/drv2.ll" || { echo "FAIL llvm l4: drv2 emit"; exit 1; }
    diff "$scratch/drv1.ll" "$scratch/drv2.ll" >/dev/null || { echo "FAIL llvm l4: IR fixpoint"; diff "$scratch/drv1.ll" "$scratch/drv2.ll" | head -20; exit 1; }
    echo "  llvm l4: IR fixpoint clean"
    # the llvm-built driver is itself a conformance subject: the smoke
    # sections' assertions re-run under it (hello, features, match,
    # methods — same markers as their native sections)
    out=$("$LLVMOXL" run examples/hello.oxl)
    [ "$out" = "hello, world" ] || { echo "FAIL llvm l4 driver hello: $out"; exit 1; }
    out=$("$LLVMOXL" run examples/features.oxl)
    [ "$(tail -1 <<<"$out")" = "done" ] || { echo "FAIL llvm l4 driver features"; exit 1; }
    out=$(with_timeout 60 "$LLVMOXL" run tests/match.oxl)
    grep -q 'match ok' <<<"$out" || { echo "FAIL llvm l4 driver match: $out"; exit 1; }
    out=$(with_timeout 60 "$LLVMOXL" run tests/methods.oxl)
    grep -q 'methods ok' <<<"$out" || { echo "FAIL llvm l4 driver methods: $out"; exit 1; }
    echo "  llvm l4: llvm-built driver smoke ok"
    # cross-lane parity table — one line per corpus file: native-lane
    # binary output vs llvm-lane binary output, byte-diffed. The
    # trap-expectation files are l3's; every file here exits 0.
    l4_par() {
        local f="$1" cout lout
        "$OXL" build "tests/$f.oxl" -o "$scratch/$f-c$EXE" || { echo "FAIL llvm l4 parity $f: native build"; return 1; }
        "$OXL" build --target llvm "tests/$f.oxl" -o "$scratch/$f-l$EXE" || { echo "FAIL llvm l4 parity $f: llvm build"; return 1; }
        cout=$(with_timeout 60 "$scratch/$f-c$EXE" 2>&1) || { echo "FAIL llvm l4 parity $f: native run"; return 1; }
        lout=$(with_timeout 60 "$scratch/$f-l$EXE" 2>&1) || { echo "FAIL llvm l4 parity $f: llvm run"; return 1; }
        [ "$cout" = "$lout" ] || { echo "FAIL llvm l4 parity $f: $cout vs $lout"; return 1; }
        echo "  llvm l4 parity: $f ok"
    }
    for f in select chan_own chanbuf chanbuf_close scope_exit orphan_join defer_order pairfwd susp_closure zero_str match methods fnval d5_qual susp_ownarg spawn_forms iface_susp iface_susp_shim iface_susp_pair iface_susp_nested iface_susp_rewrap iface_susp_prop iface_susp_convdest iface_susp_cancel iface_susp_ownarg vtab_fn closure_mcall closure_fnfield closure_shadow shadow_type shadow_callee shadow_probe; do
        par "l4-$f" l4_par "$f"
    done
    par_join "llvm l4 parity" || exit 1
    # conc_ping/conc_scale/select_fair/stdmods_test stay out of the
    # diff table — scheduling/fairness counters and wall-clock prints
    # make their output nondeterministic; l2/l3 already marker-gate
    # them.
    # llvm_abi_check both ways: the shim compiles against rt.h for
    # both emits, so the same probe binary contract holds on either
    # lane — outputs must match byte-for-byte.
    "$CGENEXE" tests/llvm_abi_check.oxl > "$scratch/abi.c" || { echo "FAIL llvm l4 abi: native emit"; exit 1; }
    "$CC" -O0 -Iruntime "$scratch/abi.c" tests/llvm_abi_shim.c runtime/rt.c $l4libs -o "$scratch/abi-c$EXE" || { echo "FAIL llvm l4 abi: native cc"; exit 1; }
    "$CGENEXE" --emit llvm tests/llvm_abi_check.oxl > "$scratch/abi-l4.ll" || { echo "FAIL llvm l4 abi: llvm emit"; exit 1; }
    clang -O0 -Iruntime "$scratch/abi-l4.ll" tests/llvm_abi_shim.c runtime/rt.c $l4libs -o "$scratch/abi-l$EXE" || { echo "FAIL llvm l4 abi: clang"; exit 1; }
    # slice.heap prints a live alloc address — mask it before the diff
    cout=$(with_timeout 30 "$scratch/abi-c$EXE" 2>&1 | sed 's/slice.heap=.*/slice.heap=X/') || { echo "FAIL llvm l4 abi: native run"; exit 1; }
    lout=$(with_timeout 30 "$scratch/abi-l$EXE" 2>&1 | sed 's/slice.heap=.*/slice.heap=X/') || { echo "FAIL llvm l4 abi: llvm run"; exit 1; }
    [ "$cout" = "$lout" ] || { echo "FAIL llvm l4 abi parity: $cout vs $lout"; exit 1; }
    grep -q "llvm_abi_check ok" <<<"$lout" || { echo "FAIL llvm l4 abi: $lout"; exit 1; }
    echo "  llvm l4 parity: llvm_abi_check ok"
else
    echo "  (skipped: clang not installed — the lane's only consumer)"
fi


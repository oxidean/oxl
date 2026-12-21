#!/usr/bin/env python3
"""bench/run.py — cross-language perf harness (WI-0051, ADR-0036).

Compiles each bench/corpus/<name>.{oxl,go,rs} in every lane it can,
verifies byte-equal stdout across lanes, then times runs.

Methodology (binding, ADR-0036):
  - runtime: median of N timed runs (first dropped as warmup), min
    reported alongside; peak RSS per binary from per-child wait4
    rusage (NOT the RUSAGE_CHILDREN running-max)
  - build: cold (fresh caches/target) and warm, reported separately
  - correctness: byte-equal stdout across all lanes before timing
  - a lane that can't build reports status=skip + reason — never a
    fabricated number

Usage: bench/run.py [--all] [--reps N] [--oxl PATH] [--out DIR]
"""

import concurrent.futures
import json
import os
import platform
import statistics
import subprocess
import sys
import tempfile
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CORPUS = os.path.join(REPO, "bench", "corpus")
RESULTS = os.path.join(REPO, "bench", "results")
BINDIR = os.path.join(REPO, "bench", "bin")

CORE = ["fib", "loops", "slicechurn", "mapops", "concat", "lines", "chanping", "hello"]
EXTENDED = ["matmul", "tree", "splitjoin", "fmt", "json", "spawnscale"]

OXL = os.environ.get("OXL") or os.path.join(REPO, "target", "oxl")
N_REPS = 5
JOBS = 8  # parallel build/verify workers; timed runs stay serial


def toolchain_versions():
    def grab(cmd):
        try:
            return subprocess.run(cmd, capture_output=True, text=True, timeout=15).stdout.strip() or "?"
        except Exception as e:
            return "missing: " + str(e)
    return {
        "oxl": grab([OXL, "version"]),
        "go": grab(["go", "version"]),
        "rustc": grab(["rustc", "--version"]),
        "host": platform.platform() + " " + platform.machine(),
        "host_short": platform.system() + " " + platform.machine(),
        "head_sha": grab(["git", "-C", REPO, "rev-parse", "HEAD"]),
    }


def timed_run(cmd, env=None):
    """Run once; return (stdout, elapsed_ms, maxrss_kb, exitcode).

    Per-child rusage via os.wait4 — captures THIS child's peak RSS,
    not the running max over all children."""
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                            env=env)
    t0 = time.monotonic()
    out = proc.stdout.read()
    ms = (time.monotonic() - t0) * 1000.0
    _, status, ru = os.wait4(proc.pid, 0)
    proc.returncode = status
    return out, ms, ru.ru_maxrss, os.waitstatus_to_exitcode(status)


def build_cmds(name):
    """Return {lane: (cmd, env_extra_or_None)} for one bench."""
    oxl_src = os.path.join(CORPUS, name + ".oxl")
    go_src = os.path.join(CORPUS, name + ".go")
    rs_src = os.path.join(CORPUS, name + ".rs")
    return {
        "oxl-c": ([OXL, "build", oxl_src, "-o", os.path.join(BINDIR, name + "_oxlc"), "--target", "c"], None),
        "oxl-native": ([OXL, "build", oxl_src, "-o", os.path.join(BINDIR, name + "_oxln"), "--target", "native"], None),
        "go": (["go", "build", "-o", os.path.join(BINDIR, name + "_go"), go_src], None),
        "rust": (["rustc", "-O", "-o", os.path.join(BINDIR, name + "_rs"), rs_src], None),
    }


def build_one(cmd, cold, name, lane):
    """Time one build; cold clears what each toolchain caches."""
    env = dict(os.environ)
    tmpcache = None
    if cold and lane == "go":
        tmpcache = tempfile.mkdtemp(prefix="gocache_")
        env["GOCACHE"] = tmpcache
    t0 = time.monotonic()
    r = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=600)
    ms = (time.monotonic() - t0) * 1000.0
    if tmpcache:
        import shutil
        shutil.rmtree(tmpcache, ignore_errors=True)
    ok = r.returncode == 0
    note = "" if ok else (r.stderr.strip().splitlines() or ["build failed"])[0]
    return ok, ms, note


def bench_build(name):
    """Build every lane for one bench (cold then warm). Parallel-safe —
    build wall-times are recorded but contend with sibling builds, so
    treat them as approximate on multi-bench runs."""
    lanes = build_cmds(name)
    res = {}
    for lane, (cmd, _) in lanes.items():
        entry = {"status": "ok"}
        ok, cold_ms, note = build_one(cmd, True, name, lane)
        if not ok:
            entry["status"] = "skip"
            entry["reason"] = note[:200]
            res[lane] = entry
            continue
        warm = [build_one(cmd, False, name, lane)[1] for _ in range(3)]
        entry["build_cold_ms"] = round(cold_ms, 1)
        entry["build_warm_ms"] = round(statistics.median(warm), 1)
        entry["size_bytes"] = os.path.getsize(cmd[cmd.index("-o") + 1])
        res[lane] = entry
    return res


def bench_verify(name, res):
    """Byte-equal stdout gate across OK lanes — runs each binary once.
    Not timed; safe to run concurrently with other benches."""
    lanes = build_cmds(name)
    outs = {}
    for lane, (cmd, _) in lanes.items():
        if res[lane]["status"] != "ok":
            continue
        exe = cmd[cmd.index("-o") + 1]
        out, _, _, rc = timed_run([exe])
        if rc != 0:
            res[lane] = {"status": "skip", "reason": "exit " + str(rc)}
            continue
        outs[lane] = out
    ref = None
    for lane, out in outs.items():
        if ref is None:
            ref = out
        elif out != ref:
            res[lane] = {"status": "fail", "reason": "stdout differs from reference lane",
                         "got": out[:200].decode("utf-8", "replace")}
    return res, outs


def bench_time(name, res, outs, reps):
    """Timed runs — MUST stay serial across benches: concurrent timed
    loops contend for CPU and corrupt the medians the baseline records."""
    lanes = build_cmds(name)
    for lane, (cmd, _) in lanes.items():
        if res[lane]["status"] != "ok":
            continue
        exe = cmd[cmd.index("-o") + 1]
        times, rss = [], 0
        for i in range(reps + 1):
            _, ms, ru, rc = timed_run([exe])
            if rc != 0:
                break
            if i == 0:
                continue  # warmup
            times.append(ms)
            rss = max(rss, ru)
        if len(times) == reps:
            res[lane]["run_median_ms"] = round(statistics.median(times), 2)
            res[lane]["run_min_ms"] = round(min(times), 2)
            res[lane]["rss_kb"] = rss
            res[lane]["out"] = outs[lane].decode("utf-8", "replace").strip()[:120]
        else:
            res[lane] = {"status": "fail", "reason": "run exited nonzero"}
    return res


def render_table(record):
    lanes = ["oxl-c", "oxl-native", "go", "rust"]
    hdr = "| bench | lane | build cold | build warm | run median | run min | rss kB | size B |"
    sep = "|---|---|---|---|---|---|---|---|"
    rows = [hdr, sep]
    for name, lanes_map in record["benches"].items():
        for lane in lanes:
            e = lanes_map.get(lane, {"status": "skip"})
            if e.get("status") != "ok":
                rows.append(f"| {name} | {lane} | — | — | {e.get('status')} | — | — | — |")
                continue
            rows.append("| {} | {} | {:.1f} | {:.1f} | {:.2f} | {:.2f} | {} | {} |".format(
                name, lane, e["build_cold_ms"], e["build_warm_ms"],
                e["run_median_ms"], e["run_min_ms"], e["rss_kb"], e["size_bytes"]))
    return "\n".join(rows)


def main():
    global JOBS
    reps = N_REPS
    benches = list(CORE)
    args = sys.argv[1:]
    if "--all" in args:
        benches += [b for b in EXTENDED if os.path.exists(os.path.join(CORPUS, b + ".oxl"))]
    if "--reps" in args:
        reps = int(args[args.index("--reps") + 1])
    if "--jobs" in args:
        JOBS = int(args[args.index("--jobs") + 1])
    os.makedirs(BINDIR, exist_ok=True)
    os.makedirs(RESULTS, exist_ok=True)

    record = {"ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
              "methodology": "median-of-%d warmup-dropped, min alongside, per-child wait4 RSS, cold+warm builds, byte-equal gate (ADR-0036); builds+verify parallel, timed runs serial" % reps,
              "toolchains": toolchain_versions(),
              "benches": {}}

    # Phase A+B parallel: builds and the byte-equal gate don't need a
    # quiet machine. Timers inside build_one contend across workers —
    # build_*_ms are approximate under --jobs > 1.
    built = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as ex:
        futs = {ex.submit(bench_build, n): n for n in benches}
        for fut in concurrent.futures.as_completed(futs):
            n = futs[fut]
            built[n] = fut.result()
            sys.stderr.write("built %s\n" % n)
    verified = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as ex:
        futs = {ex.submit(bench_verify, n, built[n]): n for n in benches}
        for fut in concurrent.futures.as_completed(futs):
            n = futs[fut]
            res, outs = fut.result()
            verified[n] = (res, outs)
            sys.stderr.write("verified %s\n" % n)

    # Phase C serial: timed runs must not overlap — see bench_time.
    for name in benches:
        sys.stderr.write("bench %s ...\n" % name)
        res, outs = verified[name]
        record["benches"][name] = bench_time(name, res, outs, reps)

    ts = time.strftime("%Y%m%d-%H%M%S", time.gmtime())
    path = os.path.join(RESULTS, ts + ".json")
    with open(path, "w") as f:
        json.dump(record, f, indent=2)
    table = render_table(record)
    md = os.path.join(RESULTS, ts + ".md")
    with open(md, "w") as f:
        f.write("# bench %s\n\n%s\n" % (record["ts"], table))
    print(table)
    sys.stderr.write("\nresults: %s\n" % path)


if __name__ == "__main__":
    main()

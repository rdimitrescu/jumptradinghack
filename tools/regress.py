#!/usr/bin/env python3
"""E (#13): regression test on per-message counts.

Runs a workload's consumer under the observer (launch mode, no feature flags,
so only the required Sample keys), divides the eBPF counters by the number of
messages the consumer processed, and compares the result with a committed
baseline. Counts per message are near-deterministic even on a noisy machine;
timings are not, so timings are shown but never gate.

Usage:
    tools/regress.py record --target net-iovec --name net-consumer
    tools/regress.py check  --target io-net    --name net-consumer

    --target   Bazel target prefix in io-intensive/BUILD.bazel (see TARGETS)
    --name     key in the baseline file (default: the target); the same app
               in two versions shares one name
    --baseline baseline JSON (default: tools/regress-baseline.json)
    --runs N   runs per measurement, the median is used (default 1)
    --tolerance R  relative slack before a metric fails (default 0.10)

Gated metric (lower is better):
    syscalls/msg   sum of syscall_count over all Samples / messages

Context switches and page faults per message are not gated: the observer does
not report them. Messages = lines the consumer wrote to updates.log (one per
packet processed), which is exact and needs no observer feature.

Exit status: 0 pass, 1 regression, 2 setup or run error.
Root: the observer runs through `sudo -n` unless already root.
"""

import argparse
import json
import os
import platform
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BASELINE = os.path.join(ROOT, "tools", "regress-baseline.json")

# target prefix -> variant directory under io-intensive/ (io-intensive/BUILD.bazel)
TARGETS = {
    "io-net": "net-sock",
    "net-iovec": "net-sock-iovec",
    "io-unix": "unix-sock",
}

# metric key -> (label, absolute slack). A metric fails when the candidate is
# above baseline * (1 + tolerance) AND above baseline + absolute slack.
GATED = {
    "syscalls_per_msg": ("syscalls/msg", 0.05),
}


class RunError(Exception):
    pass


def bazel_bin():
    out = subprocess.run(["bazel", "info", "bazel-bin"], cwd=ROOT,
                         capture_output=True, text=True)
    if out.returncode != 0:
        raise RunError("bazel info bazel-bin failed:\n" + out.stderr)
    return out.stdout.strip()


def build(target):
    labels = ["//observer:observer",
              f"//io-intensive:{target}-producer",
              f"//io-intensive:{target}-consumer"]
    r = subprocess.run(["bazel", "build", *labels], cwd=ROOT,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    if r.returncode != 0:
        raise RunError("bazel build failed:\n" + r.stderr[-3000:])


def parse_samples(path):
    """Sample lines only; skips event lines and anything that is not JSON."""
    samples = []
    with open(path) as f:
        for line in f:
            try:
                s = json.loads(line)
            except ValueError:
                continue
            if isinstance(s, dict) and "event" not in s and "syscall_count" in s:
                samples.append(s)
    return samples


def run_once(target, binroot):
    """One producer + observed consumer run, in a scratch directory so the
    workload tree stays clean (the consumer writes updates.log in its cwd,
    the producer reads ../updates*.txt)."""
    observer = os.path.join(binroot, "observer", "observer")
    producer = os.path.join(binroot, "io-intensive", f"{target}-producer")
    consumer = os.path.join(binroot, "io-intensive", f"{target}-consumer")
    for f in (observer, producer, consumer):
        if not os.access(f, os.X_OK):
            raise RunError(f"missing binary {f}")
    sudo = [] if os.geteuid() == 0 else ["sudo", "-n"]

    with tempfile.TemporaryDirectory(prefix="regress-") as tmp:
        for name in ("updates.txt", "updates__10k.txt"):
            os.symlink(os.path.join(ROOT, "io-intensive", name), os.path.join(tmp, name))
        run = os.path.join(tmp, "run")
        os.mkdir(run)
        out_path = os.path.join(tmp, "out.json")
        err_path = os.path.join(tmp, "observer.log")

        prod = subprocess.Popen([producer], cwd=run,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            time.sleep(0.5)  # the producer must be listening first
            if prod.poll() is not None:
                raise RunError(f"producer exited early with status {prod.returncode}")
            t0 = time.monotonic()
            with open(out_path, "w") as out, open(err_path, "w") as err:
                try:
                    rc = subprocess.run(["timeout", "300", *sudo, observer, "--", consumer],
                                        cwd=run, stdout=out, stderr=err).returncode
                except FileNotFoundError as e:
                    raise RunError(str(e))
            wall = time.monotonic() - t0
            try:
                prod.wait(timeout=10)
            except subprocess.TimeoutExpired:
                pass
        finally:
            if prod.poll() is None:
                prod.kill()
                prod.wait()

        errtext = open(err_path).read()
        if rc != 0:
            raise RunError(f"observer exited with status {rc}:\n{errtext[-2000:]}")
        samples = parse_samples(out_path)
        if not samples:
            raise RunError("observer printed no Sample line:\n" + errtext[-2000:])
        log = os.path.join(run, "updates.log")
        messages = sum(1 for _ in open(log)) if os.path.exists(log) else 0
        if messages == 0:
            raise RunError("consumer processed no messages (empty updates.log)")

    syscalls = sum(s["syscall_count"] for s in samples)
    errors = sum(s["syscall_errors"] for s in samples)
    return {
        "messages": messages,
        "syscall_count": syscalls,
        "syscall_errors": errors,
        "samples": len(samples),
        "syscalls_per_msg": syscalls / messages,
        "wall_s": wall,
    }


def measure(target, runs):
    if target not in TARGETS:
        raise RunError(f"unknown target {target!r}; known: {', '.join(TARGETS)}")
    build(target)
    binroot = bazel_bin()
    results = []
    for i in range(runs):
        r = run_once(target, binroot)
        print(f"  run {i + 1}/{runs}: {r['messages']} msgs, {r['syscall_count']} syscalls, "
              f"{r['syscalls_per_msg']:.4f} syscalls/msg, {r['wall_s']:.1f} s", file=sys.stderr)
        results.append(r)
        time.sleep(0.5)  # let the producer's port go before the next run
    m = {k: statistics.median_low(r[k] for r in results)
         for k in ("messages", "syscall_count", "syscall_errors", "syscalls_per_msg", "wall_s")}
    m["runs"] = runs
    m["syscalls_per_msg_range"] = [min(r["syscalls_per_msg"] for r in results),
                                   max(r["syscalls_per_msg"] for r in results)]
    m["target"] = target
    return m


def load_baseline(path):
    if not os.path.exists(path):
        return {}
    with open(path) as f:
        return json.load(f)


def cmd_record(args):
    m = measure(args.target, args.runs)
    m["kernel"] = platform.release()
    m["recorded"] = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    base = load_baseline(args.baseline)
    base[args.name or args.target] = m
    with open(args.baseline, "w") as f:
        json.dump(base, f, indent=2, sort_keys=True)
        f.write("\n")
    print(f"recorded {args.name or args.target} from {args.target}: "
          f"{m['syscalls_per_msg']:.4f} syscalls/msg -> {os.path.relpath(args.baseline)}")
    return 0


def cmd_check(args):
    name = args.name or args.target
    base = load_baseline(args.baseline).get(name)
    if base is None:
        raise RunError(f"no baseline {name!r} in {args.baseline}; run `record` first")
    cand = measure(args.target, args.runs)

    failed = []
    lines = []
    for key, (label, abs_slack) in GATED.items():
        b, c = base[key], cand[key]
        limit = max(b * (1 + args.tolerance), b + abs_slack)
        ratio = c / b if b else float("inf")
        bad = c > limit
        if bad:
            failed.append((label, b, c, ratio))
        lines.append(f"  {label:<14} {b:8.2f} -> {c:8.2f}  (x{ratio:.2f})  "
                     f"limit {limit:.2f}  {'FAIL' if bad else 'ok'}")
    lines.append(f"  {'messages':<14} {base['messages']:8d} -> {cand['messages']:8d}  (informational)")
    lines.append(f"  {'wall time':<14} {base['wall_s']:7.1f}s -> {cand['wall_s']:7.1f}s  "
                 "(informational, noisy: never gates)")

    verdict = "FAIL" if failed else "PASS"
    print(f"REGRESSION {name}: {args.target} vs baseline {base.get('target', '?')} "
          f"(tolerance +{args.tolerance:.0%})")
    print("\n".join(lines))
    if failed:
        for label, b, c, ratio in failed:
            print(f"REGRESSION {name} {label} {b:.2f} -> {c:.2f} (x{ratio:.2f}) verdict: FAIL")
    else:
        print(f"REGRESSION {name} verdict: PASS")
    return 1 if verdict == "FAIL" else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for cmd in ("record", "check"):
        p = sub.add_parser(cmd)
        p.add_argument("--target", required=True, help=", ".join(TARGETS))
        p.add_argument("--name", help="baseline key (default: the target)")
        p.add_argument("--baseline", default=DEFAULT_BASELINE)
        p.add_argument("--runs", type=int, default=1)
        p.add_argument("--tolerance", type=float, default=0.10)
    args = ap.parse_args()
    if args.runs < 1:
        ap.error("--runs must be >= 1")
    try:
        return cmd_record(args) if args.cmd == "record" else cmd_check(args)
    except RunError as e:
        print(f"REGRESSION ERROR: {e}", file=sys.stderr)
        return 2
    except Exception as e:  # a crash must not look like a regression (exit 1)
        print(f"REGRESSION ERROR: {type(e).__name__}: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())

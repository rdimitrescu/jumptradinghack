#!/usr/bin/env python3
"""G (#15): the agent loop. µblame judges, the agent acts.

1. Run the consumer under µblame (--diagnose) with a noisy neighbour on its core.
2. Read D's finding: the culprit and the exact fix command.
3. The "agent" applies the fix, but only if it is on a safe allowlist
   (taskset of a process the user owns, cpu.max of the user's own cgroup).
   A culprit with several pids (one comm, DI1 #49) gets one taskset per pid,
   joined with "; "; each part is checked on its own, and nothing is applied
   unless every part passes. Fallback, reported as "also_moved" in the verdict:
   other processes of the neighbour's session with the culprit's comm that are
   still on the finding's CPU are moved the same way (a burst can show A3 only
   one of them, so the estimate covers fewer pids than were moved).
4. Run again and check: did p99 drop as D estimated?
5. Print a verdict, also as one JSON line ({"event":"fix_verdict",...}) for CI.

--tui (DI13 #61): both runs stream into tools/tui.py; between them a frame shows
the agent's proposal and the allowlist decision ({"event":"agent_proposal",...});
the last frame is the before/after panel, drawn from the fix_verdict line. Each
frame stays until q (without a terminal: printed once). The neighbour is
stress-ng when it is installed, else pinned busy loops (`sh`).

The default agent is deliberately a small script: it takes the fix of the finding with
the highest impact.gain_us (DI5 #53; without impact keys, the first finding with a fix).
--agent CMD (DI12 #60) plugs in any agent, an LLM included: CMD (a shell command) gets
every finding line and the fix_ranking line as JSON lines on stdin, and prints exactly
one line, the command to apply (empty = no fix), within 60 s. The proposal goes through
the same allowlist; the agent never runs a fix itself. fix_verdict names the agent and
its proposal; a refused or missing proposal is verdict NOT APPLIED.
See docs/features/agent-loop.md, "Plugging in your own agent".

Usage:
    tools/agent_loop.py [--cpu N] [--workload market-data|io-intensive] [--ipc unix|net] [--tui] [--agent CMD]
Needs: bazel-built observer and workloads, the sudoers rule (stress-ng optional).
"""

import argparse
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "bazel-bin")
OBSERVER = os.path.join(BIN, "observer", "observer")
TUI = os.path.join(ROOT, "tools", "tui.py")
PREFIX = {"market-data": "md", "io-intensive": "io"}
DIRS = {"unix": "unix-sock", "net": "net-sock"}

SAFE_TASKSET = re.compile(r"^taskset -a -cp ([0-9,\-]+) ([0-9]+)$")
SAFE_CPU_MAX = re.compile(r"^echo '(max|[0-9]+) [0-9]+' > (/sys/fs/cgroup/user\.slice/[A-Za-z0-9@._/\-]+/cpu\.max)$")
AGENT_TIMEOUT_S = 60


def say(who, msg, colour="0"):
    print(f"\033[{colour}m{who:>8}\033[0m  {msg}", flush=True)


def fmt_us(us):
    if us is None:
        return "–"
    return f"{us / 1e3:.2f} ms" if us >= 1e3 else f"{us:.0f} µs"


class Tui:
    """tools/tui.py fed line by line. Live in a terminal (stays until q); otherwise
    the lines are collected and the final frame is printed once."""

    def __init__(self, live):
        self.live = live
        self.lines = []
        self.proc = subprocess.Popen([sys.executable, TUI], stdin=subprocess.PIPE, text=True) if live else None

    def feed(self, line):
        self.lines.append(line)
        if self.proc:
            try:
                self.proc.stdin.write(line + "\n")
                self.proc.stdin.flush()
            except BrokenPipeError:  # q pressed before the run ended
                self.proc = None

    def close(self):
        if self.proc:
            self.proc.stdin.close()
            self.proc.wait()
        elif not self.live:
            subprocess.run([sys.executable, TUI, "--once"], input="\n".join(self.lines) + "\n", text=True,
                           env={**os.environ, "COLUMNS": os.environ.get("COLUMNS", "160")})


def frame(lines, live):
    t = Tui(live)
    for line in lines:
        t.feed(line)
    t.close()


def run_once(args, tui=None):
    """One observed run of the consumer pinned to args.cpu; returns (p99, findings, ranking, lines).
    With tui, the run's JSON lines stream into it as they come."""
    wdir = os.path.join(ROOT, args.workload, DIRS[args.ipc])
    pre = f"{PREFIX[args.workload]}-{args.ipc}"
    producer = subprocess.Popen([os.path.join(BIN, args.workload, f"{pre}-producer")],
                                cwd=wdir, stdout=subprocess.DEVNULL)
    time.sleep(0.5)
    try:
        # --tui wants every feature, as `ublame --tui` would show
        obs = subprocess.Popen(
            ["sudo", "-n", OBSERVER, "--all" if tui else "--diagnose", "-q", "--",
             "taskset", "-c", str(args.cpu), os.path.join(BIN, args.workload, f"{pre}-consumer")],
            cwd=wdir, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        lines = []
        for line in obs.stdout:
            lines.append(line.rstrip("\n"))
            if tui:
                tui.feed(lines[-1])
        obs.wait(timeout=300)
        out = "\n".join(lines)
    finally:
        producer.kill()
        producer.wait()
    p99, findings, ranking = None, [], None
    for line in out.splitlines():
        try:
            d = json.loads(line)
        except json.JSONDecodeError:
            continue
        if d.get("event") == "finding":
            findings.append(d)
        elif d.get("event") == "fix_ranking":
            ranking = d
        elif "event" not in d and d.get("message_latency_us", {}).get("p99"):
            p99 = d["message_latency_us"]["p99"]  # last Sample of the run
    if ranking and ranking.get("p99_us"):
        p99 = ranking["p99_us"]  # whole-run p99
    return p99, findings, ranking, lines


def owned_by_me(pid):
    try:
        return os.stat(f"/proc/{pid}").st_uid == os.getuid()
    except OSError:
        return False


def apply_fix(cmd):
    """The agent's hands: only allowlisted, user-owned fixes. Returns True if applied."""
    parts = cmd.split("; ")
    tasksets = [SAFE_TASKSET.match(p) for p in parts]
    if all(tasksets):
        for m in tasksets:  # check every part before applying any
            if not owned_by_me(int(m.group(2))):
                say("agent", f"refusing: pid {m.group(2)} is not mine", "33")
                return False
        for m in tasksets:
            subprocess.run(["taskset", "-a", "-cp", m.group(1), m.group(2)], check=True,
                           stdout=subprocess.DEVNULL)
        return True
    m = SAFE_CPU_MAX.match(cmd)
    if m and "/../" not in m.group(2):  # stay under user.slice
        value, path = m.group(1), m.group(2)
        if not os.path.exists(path):
            say("agent", "the cgroup is gone (transient scope ended with the run): nothing to change", "33")
            return False
        with open(path, "w") as f:
            f.write(f"{value} 100000\n")
        return True
    say("agent", f"refusing: not on the allowlist: {cmd}", "33")
    return False


def comm_of(pid):
    try:
        with open(f"/proc/{pid}/comm") as f:
            return f.read().strip()
    except OSError:
        return None


def move_same_comm(sid, finding):
    """The visible fallback: pids of session `sid` with the culprit's comm, still allowed on the
    finding's CPU and not named by the finding, get the finding's taskset. Returns them."""
    c = finding.get("culprit") or {}
    first = SAFE_TASKSET.match(finding["fix"].split("; ")[0])
    if not first or not c.get("comm"):
        return []
    named = set(c.get("pids") or [c.get("pid")])
    moved = []
    for pid in map(int, subprocess.run(["pgrep", "-s", str(sid)], capture_output=True, text=True).stdout.split()):
        try:
            on_cpu = finding.get("cpu") in os.sched_getaffinity(pid)
        except OSError:
            continue
        if pid in named or not on_cpu or comm_of(pid) != c["comm"] or not owned_by_me(pid):
            continue
        cmd = f"taskset -a -cp {first.group(1)} {pid}"
        say("agent", f"fallback, not in the estimate: $ {cmd}", "33")
        if subprocess.run(cmd.split(), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
            moved.append(pid)
    return moved


def refuse_advice(finding):
    """DI7 (#55): slow_consumer's fix is advice for a code change, never run. True if refused."""
    if finding.get("finding") != "slow_consumer":
        return False
    s, ev = finding.get("syscall") or {}, finding.get("evidence") or {}
    say("µblame", f"▲ slow_consumer: {ev.get('queued_share_pct', 0):.0f}% of latency queued; "
                  f"{s.get('name')} {s.get('per_message', 0):.2f}× per message, "
                  f"{s.get('slow_calls', 0)} calls ≥ 100 µs", "36")
    say("µblame", f"advice: {finding.get('fix')}", "36")
    say("agent", "refusing: slow_consumer's fix is advice for a code change in the consumer, "
                 "not a command on the allowlist; a person has to change the code", "33")
    return True


def proposal(finding, allowed, decision, agent="scripted", fix=None):
    """The agent's proposal and the allowlist decision, as a JSON line for the TUI."""
    return json.dumps({"event": "agent_proposal", "agent": agent, "finding": finding.get("finding"),
                       "fix": finding.get("fix") if fix is None else fix, "allowed": allowed, "decision": decision})


def gain_us(f):
    return (f.get("impact") or {}).get("gain_us")


def top_finding(findings):
    """The scripted agent's pick: the finding with a fix and the highest impact.gain_us (DI5 #53);
    without impact keys, the first finding with a fix."""
    fixable = [f for f in findings if f.get("fix")]
    if any(gain_us(f) is not None for f in fixable):
        return max(fixable, key=lambda f: gain_us(f) if gain_us(f) is not None else float("-inf"))
    return fixable[0] if fixable else None


def ask_agent(cmd, lines):
    """--agent (DI12 #60): the finding and fix_ranking lines on CMD's stdin, one command line back.
    Returns (proposed, refused): proposed "" is "no fix"; refused says why the answer is unusable."""
    findings, ranking = [], []
    for line in lines:
        try:
            d = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(d, dict) and d.get("event") == "finding":
            findings.append((d, line))
        elif isinstance(d, dict) and d.get("event") == "fix_ranking":
            ranking.append(line)
    # findings first, in the scripted agent's order (with a fix, highest impact.gain_us first), then fix_ranking
    findings.sort(key=lambda x: (not x[0].get("fix"), -(gain_us(x[0]) or 0)))
    feed = "".join(line + "\n" for line in [line for _, line in findings] + ranking)
    p = subprocess.Popen(cmd, shell=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, text=True, start_new_session=True)
    try:
        out, err = p.communicate(feed, timeout=AGENT_TIMEOUT_S)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        p.communicate()
        return None, f"no answer within {AGENT_TIMEOUT_S} s"
    if p.returncode != 0:
        tail = err.strip().splitlines()[-1:] if err.strip() else []
        return None, f"the agent exited with status {p.returncode}" + (f": {tail[0]}" if tail else "")
    out = out.strip().splitlines()
    if len(out) > 1:
        return None, f"{len(out)} lines on stdout, the contract is one command line"
    return (out[0].strip() if out else ""), None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cpu", type=int, default=os.cpu_count() - 1)
    ap.add_argument("--workload", choices=sorted(PREFIX), default="market-data")
    ap.add_argument("--ipc", choices=sorted(DIRS), default="unix")
    ap.add_argument("--neighbours", type=int, default=2)
    ap.add_argument("--tries", type=int, default=3, help="runs to get a finding before giving up")
    ap.add_argument("--tui", action="store_true", help="show both runs, the proposal and the verdict in tools/tui.py")
    ap.add_argument("--agent", metavar="CMD", help="shell command that proposes the fix: finding and fix_ranking "
                    "JSON lines on its stdin, one command line (empty = no fix) on its stdout, within 60 s")
    args = ap.parse_args()
    live = args.tui and sys.stdout.isatty()

    if shutil.which("stress-ng"):
        cmd = ["stress-ng", "--cpu", str(args.neighbours), "--taskset", str(args.cpu), "--timeout", "300s", "--quiet"]
        what = f"stress-ng --cpu {args.neighbours}"
    else:  # pinned busy loops, one session: the shell and its subshells, all `sh`
        loops = "(while :; do :; done) & " * (args.neighbours - 1) + "while :; do :; done"
        cmd = ["taskset", "-c", str(args.cpu), "sh", "-c", loops]
        what = f"{args.neighbours} busy loops (sh)"
    say("setup", f"noisy neighbour: {what} on CPU {args.cpu}; consumer pinned to CPU {args.cpu}", "2")
    stress = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    time.sleep(1)
    try:
        finding, before = None, None
        for i in range(args.tries):
            say("µblame", f"run {i + 1}: observing the consumer…", "36")
            tui = Tui(live) if args.tui else None
            before, findings, _, run1 = run_once(args, tui)
            finding = top_finding(findings)
            if tui:
                tui.close()
            if finding:
                break
            say("µblame", f"p99 {fmt_us(before)}, no finding this time; retrying", "2")
        if not finding:
            say("µblame", "no finding with a fix: nothing for the agent to do", "33")
            return 2

        if not args.agent and refuse_advice(finding):
            if args.tui:
                frame(run1 + [proposal(finding, False, "advice for a code change, not on the allowlist")], live)
            return 2
        exp = finding.get("expected_p99_us") or {}
        c = finding.get("culprit") or {}
        say("µblame", f"p99 {fmt_us(before)}  ▲ {finding['finding']}: "
                      f"{c.get('comm', 'cgroup quota')} "
                      f"(pids {', '.join(map(str, c.get('pids') or [c.get('pid', '-')]))}) on CPU {finding.get('cpu')}", "36")
        say("µblame", f"evidence: wait cpu {finding['evidence'].get('wait_cpu_share_pct', 0):.0f}% of latency, "
                      f"culprit explains {finding['evidence'].get('culprit_attributed_pct', 0):.0f}%", "36")
        say("µblame", f"fix: $ {finding['fix']}   estimate: p99 → {fmt_us(exp.get('after'))}", "36")

        agent = args.agent or "scripted"
        if args.agent:
            say("agent", f"asking: $ {args.agent}", "35")
            proposed, refused = ask_agent(args.agent, run1)
            # judged against the finding the proposal is the fix of, else the top one
            finding = next((f for f in findings if proposed and f.get("fix") == proposed), finding)
            exp = finding.get("expected_p99_us") or {}
        else:  # only the finding's own fix: it names every pid of the culprit (DI1 #49), and
            proposed, refused = finding["fix"], None  # the estimate describes exactly that
        if refused is None and not proposed:
            refused = "no fix proposed"
        applied = False
        if refused:
            say("agent", f"refusing: {refused}", "33")
        else:
            say("agent", f"{'proposes' if args.agent else 'applying'}: $ {proposed}", "35")
            applied = apply_fix(proposed)
            if not applied:
                refused = "not on the allowlist or not the user's"
        also_moved = []
        if applied and proposed == finding["fix"] and finding["finding"] == "cpu_contention":
            also_moved = move_same_comm(os.getsid(stress.pid), finding)
        tui_proposal = proposal(finding, applied, "on the allowlist, applied" if applied else f"refused: {refused}",
                                agent, proposed)
        if not applied:
            line = json.dumps({"event": "fix_verdict", "agent": agent, "proposed": proposed,
                               "finding": finding["finding"], "fix": finding["fix"], "p99_before_us": before,
                               "p99_estimated_us": exp.get("after"), "p99_after_us": None, "gain_pct": None,
                               "verdict": "NOT APPLIED", "refused": refused})
            say("verdict", f"NOT APPLIED: {refused}; nothing ran", "1;33")
            print(line, flush=True)
            if args.tui:
                frame(run1 + [tui_proposal, line], live)
            return 2
        if args.tui:
            frame(run1 + [tui_proposal], live)

        time.sleep(0.5)
        say("µblame", "rerun after the fix…", "36")
        tui = Tui(live) if args.tui else None
        after, after_findings, _, run2 = run_once(args, tui)
        if tui:
            tui.close()
        target = exp.get("after")
        ok = after is not None and before is not None and (
            (target is not None and after <= target * 1.2) or after <= before * 0.8)
        gain = (1 - after / before) * 100 if before and after else 0
        verdict = "FIXED" if ok else "NOT FIXED"
        colour = "1;32" if ok else "1;31"
        say("verdict", f"{verdict}: p99 {fmt_us(before)} → {fmt_us(after)} (−{gain:.0f}%), "
                       f"µblame estimated {fmt_us(target)}", colour)
        left = [f["finding"] for f in after_findings]
        say("verdict", "no findings left" if not left else f"findings left: {', '.join(left)}", colour)
        line = json.dumps({"event": "fix_verdict", "agent": agent, "proposed": proposed,
                           "finding": finding["finding"], "fix": finding["fix"],
                           "p99_before_us": before, "p99_estimated_us": target, "p99_after_us": after,
                           "gain_pct": round(gain, 1), "verdict": verdict, "findings_left": left,
                           "also_moved": also_moved})
        print(line, flush=True)
        if args.tui:  # the last frame: the rerun, with the before/after panel
            frame(run2 + [tui_proposal, line], live)
        return 0 if ok else 1
    finally:
        os.killpg(stress.pid, signal.SIGTERM)
        stress.wait()


if __name__ == "__main__":
    sys.exit(main())

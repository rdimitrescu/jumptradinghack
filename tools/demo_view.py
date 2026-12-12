#!/usr/bin/env python3
"""Compact, colourful views for demo_agent.sh: one run, or before vs after. Reads µblame JSON lines."""
import json
import sys

R, G, Y, C, B, D, N = "\033[1;31m", "\033[1;32m", "\033[1;33m", "\033[1;36m", "\033[1m", "\033[2m", "\033[0m"
COL = {"queued": "\033[33m", "wait_cpu": "\033[31m", "kernel": "\033[36m"}
NAME = {"queued": "waiting in the queue", "wait_cpu": "waiting for a CPU", "kernel": "kernel delivery"}


def load(path):
    out = {"p99": None, "finding": None, "parts": None, "culprit": None}
    msgs = []
    for line in open(path):
        d = json.loads(line)
        ev = d.get("event")
        if ev == "message":
            msgs.append(d)
        elif ev == "fix_ranking":
            out["p99"] = d.get("p99_us")
        elif ev == "finding" and out["finding"] is None:
            out["finding"] = d
    if msgs:
        lat = sorted(m["latency_us"] for m in msgs)
        out["p99"] = out["p99"] or lat[min(len(lat) - 1, int(0.99 * (len(lat) - 1) + 0.5))]
        if "queued_us" in msgs[0]:
            out["parts"] = {k: sum(m[k + "_us"] for m in msgs) / len(msgs) for k in ("queued", "wait_cpu", "kernel")}
    return out


def ms(us):
    return f"{us / 1e3:.2f} ms" if us is not None else "–"


def bars(parts, width=30):
    tot = sum(parts.values()) or 1
    lines = []
    for k in ("queued", "wait_cpu", "kernel"):
        share = parts[k] / tot
        lines.append(f"    {COL[k]}{'█' * max(1 if share > 0.005 else 0, round(share * width)):<{width}}{N} "
                     f"{share * 100:5.1f} %  {NAME[k]}")
    return "\n".join(lines)


def view(path, good=False):
    r = load(path)
    colour = G if good else R
    print(f"\n    p99 latency   {colour}{B}{ms(r['p99'])}{N}\n")
    if r["parts"]:
        print(f"    {D}why each message waited:{N}")
        print(bars(r["parts"]))
    f = r["finding"]
    if f:
        c = f.get("culprit") or {}
        print(f"\n    {R}▲ problem{N}  {B}{c.get('comm', '?')}{N} runs on the consumer's CPU {f.get('cpu')} "
              f"and explains {f.get('evidence', {}).get('culprit_attributed_pct', 0):.0f} % of the wait")
        print(f"    {G}✚ fix{N}      {B}$ {f.get('fix')}{N}   {D}(expected p99 → "
              f"{ms((f.get('expected_p99_us') or {}).get('after'))}){N}")
    else:
        print(f"\n    {G}✓ nothing to fix{N}")


def compare(before, after):
    a, b = load(before), load(after)
    gain = (1 - b["p99"] / a["p99"]) * 100 if a["p99"] and b["p99"] else 0
    top = max(a["p99"] or 0, b["p99"] or 0) or 1
    w = 46
    print(f"\n    {D}p99 latency{N}")
    print(f"    before  {R}{'█' * max(1, round(a['p99'] / top * w)):<{w}}{N} {R}{B}{ms(a['p99'])}{N}")
    print(f"    after   {G}{'█' * max(1, round(b['p99'] / top * w)):<{w}}{N} {G}{B}{ms(b['p99'])}{N}")
    ok = b["p99"] < a["p99"] * 0.8 and not b["finding"]
    verdict = f"{G}{B}FIXED{N}" if ok else f"{R}{B}NOT FIXED{N}"
    print(f"\n    {verdict}   p99 −{gain:.0f} %   ·   left to fix: {B}{'nothing' if not b['finding'] else b['finding']['finding']}{N}")
    print(f"    {D}µblame found the cause, the agent applied µblame's fix, µblame verified it on a new run.{N}")


def has_finding(path):
    return load(path)["finding"] is not None


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "view":
        view(sys.argv[2], good=len(sys.argv) > 3)
    elif cmd == "compare":
        compare(sys.argv[2], sys.argv[3])
    elif cmd == "has-finding":
        sys.exit(0 if has_finding(sys.argv[2]) else 1)
    elif cmd == "fix":
        print(load(sys.argv[2])["finding"]["fix"])

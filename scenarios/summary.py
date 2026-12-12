#!/usr/bin/env python3
"""One-line summary of a µblame result file: messages, latency, breakdown, syscalls."""
import json
import sys


def pct(xs, p):
    if not xs:
        return 0.0
    xs = sorted(xs)
    return xs[min(len(xs) - 1, int(p * (len(xs) - 1) + 0.5))]


def summarize(path):
    events, samples, others = [], [], []
    with open(path) as f:
        for line in f:
            d = json.loads(line)
            if d.get("event") == "message":
                events.append(d)
            elif "event" not in d:
                samples.append(d)
            else:
                others.append(d)
    lat = [e["latency_us"] for e in events]
    hist = [sum(s["syscall_duration_histogram"][i] for s in samples) for i in range(5)]
    out = {
        "file": path,
        "messages": len(events),
        "latency_us": {"p50": round(pct(lat, 0.5), 1), "p99": round(pct(lat, 0.99), 1),
                       "max": round(max(lat), 1) if lat else 0},
        "syscalls": sum(hist),
        "syscall_hist": hist,
    }
    if events and "queued_us" in events[0]:
        n = len(events)
        out["breakdown_avg_us"] = {
            k: round(sum(e[k + "_us"] for e in events) / n, 1)
            for k in ("queued", "wait_cpu", "kernel")
        }
    culprits = {}
    for e in events:
        c = e.get("culprit")
        if c:
            key = f'{c.get("comm")}({c.get("pid")})'
            culprits[key] = culprits.get(key, 0) + 1
    if culprits:
        out["top_culprits"] = sorted(culprits.items(), key=lambda kv: -kv[1])[:3]
    for o in others:
        if o.get("event") == "fix_ranking" and o.get("fixes"):
            best = o["fixes"][0]
            out["best_fix"] = {"fix": best["fix"], "p99_us": o.get("p99_us"),
                               "p99_after_us": best.get("p99_after_us"), "gain_pct": best.get("gain_pct")}
    print(json.dumps(out))


for p in sys.argv[1:]:
    summarize(p)

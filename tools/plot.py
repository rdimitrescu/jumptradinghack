#!/usr/bin/env python3
"""Plot observer output (JSON lines) as PNGs, one set per run.

Usage:
    tools/plot.py [DIR_OR_FILE ...] [-o OUTDIR]

With no input, reads results/*.json and results-alex/*.json. Each input file
is one run. A line with an "event" key is an event (A1 adds
{"event":"message",...}); every other line is an interval Sample.

Per run, written to OUTDIR/<input dir name>/<run>/:
    syscall_hist.png      summed syscall_duration_histogram over all Samples
    syscalls_per_sec.png  syscall_count per second over time
    latency_hist.png      A1 message latency histogram       (only with A1 data)
    latency_breakdown.png A2 queued / wait_cpu / kernel       (only with A2 data)

Needs Python 3 and matplotlib, no root.
"""

import argparse
import glob
import json
import math
import os
import sys

import matplotlib

matplotlib.use("Agg")  # headless: no display needed
import matplotlib.pyplot as plt  # noqa: E402

DEFAULT_INPUTS = ["results", "results-alex"]

# observer/bucket.h: <10us, <100us, <1ms, <10ms, >=10ms
SYSCALL_BUCKETS = ["<10µs", "<100µs", "<1ms", "<10ms", "≥10ms"]

# A1 message_latency_hist: log2 buckets in µs, <1, <2, ... <65536, >=65536
LAT_BUCKETS = ["<%d" % (1 << i) for i in range(17)] + ["≥65536"]

PARTS = [("queued", "#4C78A8"), ("wait_cpu", "#F58518"), ("kernel", "#54A24B")]
DPI = 100


def unit_for(us):
    """(divisor, unit) so that a µs value reads naturally: µs, ms or s."""
    if us >= 1e6:
        return 1e6, "s"
    if us >= 1e3:
        return 1e3, "ms"
    return 1.0, "µs"


def fmt_us(us):
    div, unit = unit_for(us)
    return f"{us / div:,.1f} {unit}"


def load_run(path):
    """Return (samples, events) from one JSON-lines file.

    Bad lines (e.g. a truncated last line from a killed observer) are skipped.
    """
    samples, events = [], []
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            try:
                obj = json.loads(line)
            except json.JSONDecodeError:
                print(f"  {path}:{n}: not JSON, skipped", file=sys.stderr)
                continue
            if not isinstance(obj, dict):
                continue
            (events if "event" in obj else samples).append(obj)
    return samples, events


def sum_lists(lists):
    out = []
    for lst in lists:
        if len(lst) > len(out):
            out.extend([0] * (len(lst) - len(out)))
        for i, v in enumerate(lst):
            out[i] += v
    return out


def save(fig, path):
    fig.tight_layout()
    fig.savefig(path, dpi=DPI)
    plt.close(fig)
    return path


def bar_hist(ax, labels, counts, color):
    xs = range(len(counts))
    bars = ax.bar(xs, counts, color=color)
    ax.set_xticks(list(xs))
    ax.set_xticklabels(labels[: len(counts)], rotation=45 if len(counts) > 6 else 0,
                       ha="right" if len(counts) > 6 else "center")
    ax.bar_label(bars, labels=[f"{c:,}" if c else "" for c in counts], fontsize=8)
    ax.set_ylabel("count")
    ax.margins(y=0.12)


def plot_syscall_hist(run, samples, out):
    hist = sum_lists(s.get("syscall_duration_histogram", []) for s in samples)
    if not hist:
        return None
    hist += [0] * (len(SYSCALL_BUCKETS) - len(hist))
    fig, ax = plt.subplots(figsize=(7, 4))
    bar_hist(ax, SYSCALL_BUCKETS, hist, "#4C78A8")
    total = sum(hist)
    ax.set_title(f"{run}: syscall duration\n{total:,} syscalls in {len(samples)} Samples")
    ax.set_xlabel("syscall duration")
    return save(fig, os.path.join(out, "syscall_hist.png"))


def plot_syscalls_per_sec(run, samples, out):
    pts = [(s["timestamp"], s.get("syscall_count", 0)) for s in samples
           if "timestamp" in s]
    if not pts:
        return None
    t0 = pts[0][0]
    xs, ys = [], []
    prev = None
    for ts, count in pts:
        # Samples are one per Interval (1 s); divide by the real gap when known.
        dt = ts - prev if prev is not None and ts > prev else 1
        xs.append(ts - t0)
        ys.append(count / dt)
        prev = ts
    fig, ax = plt.subplots(figsize=(7, 4))
    ax.plot(xs, ys, marker="o", markersize=4, color="#4C78A8")
    ax.set_title(f"{run}: syscalls per second\n{sum(c for _, c in pts):,} syscalls in total")
    ax.set_xlabel("seconds since first Sample")
    ax.set_ylabel("syscalls / s")
    ax.set_ylim(bottom=0)
    ax.grid(alpha=0.3)
    return save(fig, os.path.join(out, "syscalls_per_sec.png"))


def messages(events):
    return [e for e in events if e.get("event") == "message" and "latency_us" in e]


def plot_latency_hist(run, samples, events, out):
    msgs = messages(events)
    hist = sum_lists(s["message_latency_hist"] for s in samples
                     if isinstance(s.get("message_latency_hist"), list))
    if not any(hist) and msgs:
        # No per-Sample histogram: bin the events the same way (log2 µs).
        hist = [0] * len(LAT_BUCKETS)
        for e in msgs:
            us = e["latency_us"]
            i = 0 if us < 1 else min(int(math.log2(us)) + 1, len(LAT_BUCKETS) - 1)
            hist[i] += 1
    if not any(hist):
        return None
    # Trim empty buckets at both ends so the bars stay readable.
    lo = next(i for i, c in enumerate(hist) if c)
    hi = len(hist) - next(i for i, c in enumerate(reversed(hist)) if c)
    fig, ax = plt.subplots(figsize=(7, 4))
    bar_hist(ax, LAT_BUCKETS[lo:hi], hist[lo:hi], "#B279A2")
    title = f"{run}: message latency ({sum(hist):,} messages)"
    if msgs:
        lat = sorted(e["latency_us"] for e in msgs)
        p50 = lat[len(lat) // 2]
        p99 = lat[min(len(lat) - 1, int(len(lat) * 0.99))]
        title += f"\np50 {fmt_us(p50)}, p99 {fmt_us(p99)}, max {fmt_us(lat[-1])}"
    ax.set_title(title)
    ax.set_xlabel("producer → consumer latency (µs, log2 buckets)")
    return save(fig, os.path.join(out, "latency_hist.png"))


def breakdown_averages(samples, msgs):
    """Average queued / wait_cpu / kernel in µs, or None."""
    with_parts = [e for e in msgs if all(f"{p}_us" in e for p, _ in PARTS)]
    if with_parts:
        n = len(with_parts)
        return {p: sum(e[f"{p}_us"] for e in with_parts) / n for p, _ in PARTS}, n
    # Fall back to the per-Sample averages, weighted by messages per Sample.
    tot, n = {p: 0.0 for p, _ in PARTS}, 0
    for s in samples:
        avg = s.get("breakdown_avg_us")
        if not isinstance(avg, dict):
            continue
        w = s.get("messages", 1) or 0
        for p, _ in PARTS:
            tot[p] += avg.get(p, 0) * w
        n += w
    if not n:
        return None
    return {p: v / n for p, v in tot.items()}, n


def plot_breakdown(run, samples, events, out):
    msgs = messages(events)
    res = breakdown_averages(samples, msgs)
    if res is None:
        return None
    avg, n = res
    with_parts = [e for e in msgs if all(f"{p}_us" in e for p, _ in PARTS)]

    ncols = 2 if with_parts else 1
    fig, axes = plt.subplots(1, ncols, figsize=(6 * ncols, 4), squeeze=False)

    # Left: one stacked bar of the average parts.
    ax = axes[0][0]
    left = 0.0
    total = sum(avg.values())
    div, unit = unit_for(total)
    for p, color in PARTS:
        v = avg[p]
        ax.barh([0], [v / div], left=left, color=color, height=0.5,
                label=f"{p} {fmt_us(v)} ({100 * v / total:.0f}%)" if total else p)
        left += v / div
    ax.set_yticks([])
    ax.set_xlabel(f"{unit} (average per message)")
    ax.set_title(f"average breakdown over {n:,} messages")
    ax.legend(loc="upper center", bbox_to_anchor=(0.5, -0.25), ncol=1, frameon=False)

    # Right: every message, in arrival order, stacked.
    if with_parts:
        ax = axes[0][1]
        xs = list(range(len(with_parts)))
        div, unit = unit_for(max(e["latency_us"] for e in with_parts))
        ax.stackplot(xs, *[[e[f"{p}_us"] / div for e in with_parts] for p, _ in PARTS],
                     colors=[c for _, c in PARTS], labels=[p for p, _ in PARTS])
        ax.set_xlabel("message (arrival order)")
        ax.set_ylabel(f"latency ({unit})")
        title = "per-message breakdown"
        # A2 marks messages older than its runnable history: wait_cpu is then
        # only a lower bound (and queued absorbs the rest).
        lb = sum(1 for e in with_parts if e.get("wait_cpu_lower_bound"))
        if lb:
            title += f"\n{lb:,} of {len(with_parts):,} with wait_cpu as a lower bound"
        ax.set_title(title)
        ax.set_ylim(bottom=0)
        ax.grid(alpha=0.3)

    fig.suptitle(f"{run}: where the latency went (queued / waiting for CPU / kernel)")
    return save(fig, os.path.join(out, "latency_breakdown.png"))


def collect(inputs):
    """Yield (group, json path): group is the input directory's name."""
    for inp in inputs:
        if os.path.isdir(inp):
            group = os.path.basename(os.path.normpath(inp))
            for p in sorted(glob.glob(os.path.join(inp, "*.json"))):
                yield group, p
        elif os.path.isfile(inp):
            yield os.path.basename(os.path.dirname(os.path.abspath(inp))), inp
        else:
            print(f"warning: {inp} not found, skipped", file=sys.stderr)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("inputs", nargs="*",
                    help="directories of *.json runs or single files "
                         "(default: results results-alex)")
    ap.add_argument("-o", "--out", default="plots", help="output directory (default: plots)")
    args = ap.parse_args(argv)

    inputs = args.inputs or [d for d in DEFAULT_INPUTS if os.path.isdir(d)]
    runs = sets = skipped = 0
    for group, path in collect(inputs):
        runs += 1
        run = os.path.splitext(os.path.basename(path))[0]
        samples, events = load_run(path)
        if not samples and not events:
            print(f"{group}/{run}: empty, skipped")
            skipped += 1
            continue
        out = os.path.join(args.out, group, run)
        os.makedirs(out, exist_ok=True)
        label = f"{group}/{run}"
        written = [p for p in (
            plot_syscall_hist(label, samples, out),
            plot_syscalls_per_sec(label, samples, out),
            plot_latency_hist(label, samples, events, out),
            plot_breakdown(label, samples, events, out),
        ) if p]
        if written:
            sets += 1
        print(f"{label}: {len(samples)} Samples, {len(events)} events -> "
              f"{', '.join(os.path.basename(p) for p in written) or 'nothing to plot'}")
    print(f"{runs} runs, {sets} plotted, {skipped} empty; output in {args.out}/")
    return 0 if runs else 1


if __name__ == "__main__":
    sys.exit(main())

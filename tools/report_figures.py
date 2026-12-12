#!/usr/bin/env python3
"""Figures for REPORT.md, from the final results (results/ and results/scenarios/).

Usage: tools/report_figures.py [-o docs/img/report]
Needs Python 3 + matplotlib (+ rich and rsvg-convert for the TUI screenshots). No root.
"""

import argparse
import importlib.util
import json
import os
import subprocess
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RES = os.path.join(ROOT, "results")
SCN = os.path.join(RES, "scenarios")
C = {"queued": "#d79921", "wait_cpu": "#cc241d", "kernel": "#458588",
     "shm": "#689d6a", "unix": "#d65d0e", "net": "#458588", "grey": "#7c6f64"}
BUCKETS = ["<10µs", "<100µs", "<1ms", "<10ms", "≥10ms"]
plt.rcParams.update({"figure.dpi": 130, "axes.spines.top": False, "axes.spines.right": False,
                     "axes.titleweight": "bold", "font.size": 10})


def lines(path):
    if not os.path.exists(path):
        return []
    out = []
    with open(path) as f:
        for line in f:
            try:
                out.append(json.loads(line))
            except json.JSONDecodeError:
                pass
    return out


def samples(path):
    return [d for d in lines(path) if "event" not in d]


def messages(path):
    return [d for d in lines(path) if d.get("event") == "message"]


def total(path, key="syscall_count"):
    return sum(s.get(key, 0) for s in samples(path))


def hist(path):
    h = [0] * 5
    for s in samples(path):
        for i, v in enumerate(s.get("syscall_duration_histogram", [0] * 5)):
            h[i] += v
    return h


def save(fig, out, name):
    p = os.path.join(out, name)
    fig.tight_layout()
    fig.savefig(p)
    plt.close(fig)
    print("wrote", os.path.relpath(p, ROOT))


def fig_q1(out):
    """Syscalls per run, consumer and producer, by workload and IPC (log scale)."""
    fig, axes = plt.subplots(1, 2, figsize=(10, 3.8), sharey=True)
    wl = ["market-data", "cpu-intensive", "io-intensive"]
    for ax, role in zip(axes, ("consumer", "producer")):
        for j, ipc in enumerate(("shm", "unix", "net")):
            vals = [max(total(os.path.join(RES, f"{w}-{ipc}-{role}.json")), 0.8) for w in wl]
            xs = [i + (j - 1) * 0.27 for i in range(3)]
            bars = ax.bar(xs, vals, 0.26, label=ipc, color=C[ipc])
            for b, v in zip(bars, vals):
                ax.text(b.get_x() + b.get_width() / 2, v * 1.15, f"{int(v):,}" if v >= 1 else "0",
                        ha="center", fontsize=7, rotation=90)
        ax.set_yscale("log")
        ax.set_xticks(range(3), wl)
        ax.set_title(f"{role}: syscalls in the whole run")
    axes[0].set_ylabel("syscalls (log scale)")
    axes[0].legend(title="IPC", frameon=False)
    save(fig, out, "q1-syscalls-per-ipc.png")


def fig_q3(out):
    """Share of syscalls per duration bucket: cpu-intensive vs io-intensive consumers."""
    fig, ax = plt.subplots(figsize=(10, 3.6))
    runs = [(w, ipc) for w in ("cpu-intensive", "io-intensive") for ipc in ("shm", "unix", "net")]
    colors = ["#b8bb26", "#fabd2f", "#fe8019", "#cc241d", "#9d0006"]
    for i, (w, ipc) in enumerate(runs):
        h = hist(os.path.join(RES, f"{w}-{ipc}-consumer.json"))
        n = sum(h) or 1
        left = 0
        for b, v in enumerate(h):
            share = v / n * 100
            ax.barh(i, share, left=left, color=colors[b], label=BUCKETS[b] if i == 0 else None)
            if share >= 7:
                ax.text(left + share / 2, i, f"{share:.0f}%", ha="center", va="center", fontsize=8)
            left += share
        ax.text(101, i, f"{n:,} calls", va="center", fontsize=8, color=C["grey"])
    ax.set_yticks(range(len(runs)), [f"{w} / {ipc}" for w, ipc in runs])
    ax.invert_yaxis()
    ax.set_xlim(0, 115)
    ax.set_xlabel("% of the consumer's syscalls")
    ax.set_title("Q3: how long the consumer's syscalls took")
    ax.legend(ncol=5, frameon=False, loc="lower center", bbox_to_anchor=(0.45, -0.38))
    save(fig, out, "q3-duration-share.png")


def fig_scenarios(out):
    """Per-message latency over the run and the average breakdown, for the market-data scenarios."""
    names = [("baseline", "clean"), ("neighbour", "noisy neighbour (stress-ng on the core)"),
             ("quota", "CPU quota 1 % (cgroup)")]
    fig, axes = plt.subplots(1, 2, figsize=(11, 3.8), gridspec_kw={"width_ratios": [3, 2]})
    for key, label in names:
        m = messages(os.path.join(SCN, f"{key}-market-data-unix.json"))
        if m:
            axes[0].plot(range(len(m)), [x["latency_us"] / 1e3 for x in m], label=label, lw=1.8)
    axes[0].set_yscale("log")
    axes[0].set_xlabel("message (order of arrival)")
    axes[0].set_ylabel("latency (ms, log)")
    axes[0].set_title("Latency of every message")
    axes[0].legend(frameon=False, fontsize=8)
    ax = axes[1]
    for i, (key, label) in enumerate(names):
        m = messages(os.path.join(SCN, f"{key}-market-data-unix.json"))
        if not m or "queued_us" not in m[0]:
            continue
        parts = [sum(x[p + "_us"] for x in m) / len(m) for p in ("queued", "wait_cpu", "kernel")]
        tot = sum(parts) or 1
        left = 0
        for p, v in zip(("queued", "wait_cpu", "kernel"), parts):
            ax.barh(i, v / tot * 100, left=left, color=C[p], label=p.replace("_", " ") if i == 0 else None)
            if v / tot >= 0.08:
                ax.text(left + v / tot * 50, i, f"{v / tot * 100:.0f}%", ha="center", va="center",
                        fontsize=8, color="white")
            left += v / tot * 100
    ax.set_yticks(range(3), ["clean", "neighbour", "quota 1 %"])
    ax.invert_yaxis()
    ax.set_xlabel("% of the latency (avg per message)")
    ax.set_title("Why: queued / waiting for a CPU / kernel")
    ax.legend(frameon=False, fontsize=8, loc="lower center", bbox_to_anchor=(0.5, -0.42), ncol=3)
    save(fig, out, "scenarios-latency-and-why.png")


def fig_io_queue(out):
    """io-intensive: latency grows with the queue (unix vs net)."""
    fig, ax = plt.subplots(figsize=(10, 3.4))
    plotted = False
    for name, label in (("baseline-io-intensive-unix", "unix socket"), ("memory-io-intensive-unix", "unix socket, MemoryMax=6M")):
        m = messages(os.path.join(SCN, f"{name}.json"))
        if m:
            ax.plot(range(len(m)), [x["latency_us"] / 1e3 for x in m], lw=0.8, label=label)
            plotted = True
    if not plotted:
        plt.close(fig)
        return
    ax.set_xlabel("message (order of arrival)")
    ax.set_ylabel("latency (ms)")
    ax.set_title("io-intensive: latency is the queue behind one fsync per message")
    ax.legend(frameon=False)
    save(fig, out, "io-intensive-queue.png")


def fig_agent_loop(out, verdict=None):
    """Agent loop: p99 before, µblame's estimate, after the fix (measured)."""
    v = verdict or {"p99_before_us": 3526.155, "p99_estimated_us": 961.088, "p99_after_us": 430.921}
    vals = [v["p99_before_us"] / 1e3, v["p99_estimated_us"] / 1e3, v["p99_after_us"] / 1e3]
    fig, ax = plt.subplots(figsize=(6.5, 3.2))
    bars = ax.bar(["before\n(noisy neighbour)", "µblame's estimate\nafter the fix", "after the fix\n(measured by rerun)"],
                  vals, color=[C["wait_cpu"], C["grey"], "#98971a"])
    for b, x in zip(bars, vals):
        ax.text(b.get_x() + b.get_width() / 2, x + 0.05, f"{x:.2f} ms", ha="center")
    ax.set_ylabel("p99 latency (ms)")
    ax.set_title("Agent loop: the agent applies the fix, µblame verifies it")
    save(fig, out, "agent-loop.png")


def tui_shots(out):
    """Final TUI frames of the scenario recordings (rich SVG -> PNG)."""
    spec = importlib.util.spec_from_file_location("tui", os.path.join(ROOT, "tools", "tui.py"))
    tui = importlib.util.module_from_spec(spec)
    sys.argv = ["tui.py"]
    spec.loader.exec_module(tui)
    from rich.console import Console

    for src, name in (("neighbour-market-data-unix", "tui-neighbour"),
                      ("diagnose-quota-market-data-unix", "tui-quota"),
                      ("baseline-io-intensive-unix", "tui-io")):
        path = os.path.join(SCN, f"{src}.json")
        if not os.path.exists(path):
            continue
        s = tui.State()
        with open(path) as f:
            tui.reader(f, s, False, 1)
        con = Console(record=True, width=170, height=46, color_system="truecolor", file=open(os.devnull, "w"))
        con.print(tui.render(s), height=46)
        svg = os.path.join(out, f"{name}.svg")
        con.save_svg(svg, title="µblame")
        png = os.path.join(out, f"{name}.png")
        if subprocess.run(["rsvg-convert", "-w", "1700", svg, "-o", png]).returncode == 0:
            os.remove(svg)
            print("wrote", os.path.relpath(png, ROOT))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", "--out", default=os.path.join(ROOT, "docs", "img", "report"))
    ap.add_argument("--agent-verdict", help="fix_verdict JSON line from tools/agent_loop.py")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    fig_q1(a.out)
    fig_q3(a.out)
    fig_scenarios(a.out)
    fig_io_queue(a.out)
    fig_agent_loop(a.out, json.loads(a.agent_verdict) if a.agent_verdict else None)
    try:
        tui_shots(a.out)
    except Exception as e:  # screenshots are optional
        print("TUI screenshots skipped:", e)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""µblame demo TUI (#37): a dense, read-only live view over µblame's JSON lines.

The product is the CLI; this only renders its stream (CI and agents read the
same JSON). Layout and look borrow from instrument-style terminal tools
(braille charts with a time axis, heatmaps, tables with inline bars, tabs and
a key bar), with our own data: per-message latency and why it was slow.

Usage:
    sudo ublame --tui -- ./consumer                       # live, via the CLI
    sudo ublame --all -- ./consumer | tools/tui.py        # the same, as a pipe
    tools/tui.py FILE --replay                            # replay a recording
    tools/tui.py FILE --once                              # print one frame, exit

Keys: 1 overview · 2 messages · 3 help · space pause · t theme · q quit.
Needs Python 3 and rich, no root.
"""

import argparse
import collections
import json
import math
import re
import sys
import threading
import time

from rich import box
from rich.console import Console, Group
from rich.layout import Layout
from rich.live import Live
from rich.panel import Panel
from rich.segment import Segment
from rich.style import Style
from rich.styled import Styled
from rich.table import Table
from rich.text import Text

# ---------------------------------------------------------------- themes

THEMES = [
    {   # warm amber on near-black (default)
        "name": "amber", "bg": "#1d2021", "panel": "#3c3836", "fg": "#d5c4a1", "dim": "#7c6f64",
        "title": "bold #fe8019", "accent": "#fabd2f", "good": "#b8bb26", "bad": "#fb4934",
        "line": "#d5c4a1", "queued": "#d79921", "wait_cpu": "#fb4934", "kernel": "#83a598",
        "heat": ["#282828", "#504945", "#7c6f64", "#b57614", "#d79921", "#fabd2f", "#fbf1c7"],
    },
    {
        "name": "nord", "bg": "#2e3440", "panel": "#4c566a", "fg": "#d8dee9", "dim": "#7b88a1",
        "title": "bold #88c0d0", "accent": "#ebcb8b", "good": "#a3be8c", "bad": "#bf616a",
        "line": "#e5e9f0", "queued": "#ebcb8b", "wait_cpu": "#bf616a", "kernel": "#81a1c1",
        "heat": ["#2e3440", "#3b4252", "#434c5e", "#5e81ac", "#81a1c1", "#88c0d0", "#eceff4"],
    },
    {   # high contrast, for projectors
        "name": "mono", "bg": "black", "panel": "grey35", "fg": "white", "dim": "grey58",
        "title": "bold white", "accent": "bold white", "good": "white", "bad": "bold white",
        "line": "white", "queued": "grey50", "wait_cpu": "bold white", "kernel": "grey70",
        "heat": ["black", "grey23", "grey35", "grey50", "grey66", "grey82", "white"],
    },
]
TH = THEMES[0]
PARTS = ("queued", "wait_cpu", "kernel")
PART_LABEL = {"queued": "queued", "wait_cpu": "wait cpu", "kernel": "kernel"}
MAX_MSGS = 50000


def fmt_us(us):
    if us is None:
        return "–"
    if us >= 1e6:
        return f"{us / 1e6:.2f}s"
    if us >= 1e3:
        return f"{us / 1e3:.2f}ms"
    return f"{us:.1f}µs"


def fmt_t(sec):
    if sec >= 1:
        return f"{sec:.1f}s"
    if sec >= 1e-3:
        return f"{sec * 1e3:.1f}ms"
    return f"{sec * 1e6:.0f}µs"


def pct(sorted_xs, p):
    if not sorted_xs:
        return 0.0
    return sorted_xs[min(len(sorted_xs) - 1, int(p * (len(sorted_xs) - 1) + 0.5))]


# ---------------------------------------------------------------- state


class State:
    def __init__(self):
        self.lock = threading.Lock()
        self.msgs = []  # (t_ns, latency_us, queued, wait, kernel, symbol, culprit comm or "")
        self.slowest = []
        self.culprits = collections.Counter()
        self.culprit_us = collections.Counter()
        self.last_sample = None
        self.samples = 0
        self.syscalls = 0
        self.findings = []
        self.ranking = None
        self.proposal = None  # tools/agent_loop.py --tui: the agent's fix and the allowlist decision
        self.verdict = None  # tools/agent_loop.py: fix_verdict, the rerun's judgement
        self.pid = None
        self.done = False
        self.paused = False
        self.page = 1
        self.theme_i = 0
        self.start = time.monotonic()

    def feed(self, d):
        with self.lock:
            ev = d.get("event")
            if ev == "message":
                self._message(d)
            elif ev == "finding":
                if len(self.findings) < 4:  # D prints the top finding first: keep it
                    self.findings.append(d)
            elif ev == "fix_ranking":
                self.ranking = d
            elif ev == "agent_proposal":
                self.proposal = d
            elif ev == "fix_verdict":
                self.verdict = d
            elif ev is None:
                self.samples += 1
                self.last_sample = d
                self.syscalls += d.get("syscall_count", 0)
                self.pid = d.get("pid", self.pid)

    def _message(self, e):
        c = e.get("culprit") or {}
        row = (e.get("ts_ns", 0), e["latency_us"], e.get("queued_us"), e.get("wait_cpu_us"),
               e.get("kernel_us"), e.get("symbol", "?"), c.get("comm", ""))
        if len(self.msgs) < MAX_MSGS:
            self.msgs.append(row)
        if len(self.slowest) < 40 or row[1] > self.slowest[-1][1]:
            self.slowest.append(row)
            self.slowest.sort(key=lambda r: -r[1])
            del self.slowest[40:]
        if c and (e.get("wait_cpu_us") or 0) > 0:
            self.culprits[c.get("comm", "?")] += 1
            self.culprit_us[c.get("comm", "?")] += c.get("ran_us", 0)


# ---------------------------------------------------------------- widgets


def columns(msgs, n):
    """Split messages into n time buckets: max latency and dominant part per bucket."""
    if not msgs:
        return [None] * n, [None] * n, 0
    t0, t1 = msgs[0][0], msgs[-1][0]
    span = max(t1 - t0, 1)
    mx = [None] * n
    parts = [[0.0, 0.0, 0.0] for _ in range(n)]
    for m in msgs:
        i = min(n - 1, int((m[0] - t0) / span * n))
        if mx[i] is None or m[1] > mx[i]:
            mx[i] = m[1]
        for k in range(3):
            parts[i][k] += m[2 + k] or 0
    dom = [PARTS[max(range(3), key=lambda k: p[k])] if any(p) else None for p in parts]
    return mx, dom, span


class LatencyChart:
    """Braille line of per-message latency over time, y axis, a cause strip and a time axis."""

    def __init__(self, s, height):
        self.s, self.height = s, height

    def __rich_console__(self, console, options):
        s = self.s
        ylab = 9
        w = max(10, options.max_width - ylab)
        h = max(3, self.height - 3)
        dim = Style(color=TH["dim"])
        if not s.msgs:
            yield Text("waiting for messages…" if not s.done else "no messages", style=TH["dim"])
            return
        mx, dom, span = columns(s.msgs, w * 2)
        # Few messages over many columns leave gaps: carry the last value forward so the
        # latency reads as a continuous line instead of scattered dots.
        last = None
        for x in range(len(mx)):
            if mx[x] is None:
                mx[x] = last
            else:
                last = mx[x]
        top = (max(v for v in mx if v is not None) * 1.1) or 1
        grid = [[0] * w for _ in range(h)]
        dots = ((0x01, 0x02, 0x04, 0x40), (0x08, 0x10, 0x20, 0x80))
        prev = None
        for x, v in enumerate(mx):
            if v is None:
                continue
            y = int((1 - v / top) * (h * 4 - 1))
            ys = range(min(y, prev), max(y, prev) + 1) if prev is not None else (y,)
            for yy in ys:
                grid[yy // 4][x // 2] |= dots[x % 2][yy % 4]
            prev = y
        line = Style(color=TH["line"])
        for r in range(h):
            lab = ""
            if r == 0:
                lab = fmt_us(top)
            elif r == h - 1:
                lab = "0"
            elif r == h // 2:
                lab = fmt_us(top / 2)
            yield Segment(f"{lab:>{ylab - 1}} ", dim)
            yield Segment("".join(chr(0x2800 + c) if c else " " for c in grid[r]), line)
            yield Segment("\n")
        # cause strip: what dominated latency in each slice of time
        yield Segment(f"{'cause':>{ylab - 1}} ", dim)
        for i in range(w):
            d = dom[i * 2] or dom[i * 2 + 1]
            yield Segment("▀", Style.parse(TH[d])) if d else Segment(" ")
        yield Segment("\n")
        right = "now" if not s.done else f"+{fmt_t(span / 1e9)}"
        mid = f"+{fmt_t(span / 2e9)}"
        gap = max(2, w - 2 - len(mid) - len(right))
        yield Segment(" " * ylab + "+0" + " " * (gap // 2) + mid + " " * (gap - gap // 2) + right, dim)
        yield Segment("\n")
        legend = Text(" " * ylab)
        for p in PARTS:
            legend.append("▀ ", style=TH[p])
            legend.append(PART_LABEL[p] + "   ", style=TH["dim"])
        legend.append("dominant part of the latency at each moment", style=TH["dim"])
        yield from console.render(legend, options)


def distribution_panel(s):
    """How latencies are distributed: one bar per latency range, with % and p50/p99 marks."""
    if not s.msgs:
        return panel(Text("waiting for messages…" if not s.done else "no messages", style=TH["dim"]),
                     "How latency is distributed")
    lats = sorted(m[1] for m in s.msgs)
    n = len(lats)
    p50, p99 = pct(lats, 0.5), pct(lats, 0.99)
    # 1-2-5 ranges that cover the data, at most 8 rows
    steps = []
    v = 1.0
    while v < lats[0]:
        v *= 10
    v /= 10
    while not steps or steps[-1] <= lats[-1]:
        for m in (1, 2, 5):
            if v * m > lats[0] / 2 or not steps:
                steps.append(v * m)
        v *= 10
    steps = [x for x in steps if x <= lats[-1] * 2]
    edges = [0.0] + steps
    while len(edges) > 9:  # merge to keep it compact
        edges = edges[::2] if edges[-1] == edges[::2][-1] else edges[::2] + [edges[-1]]
    if edges[-1] <= lats[-1]:
        edges.append(lats[-1] * 1.0001)
    t = Table(box=None, expand=True, show_edge=False, pad_edge=False, header_style=TH["dim"])
    t.add_column("LATENCY", justify="right", no_wrap=True)
    t.add_column("MESSAGES", ratio=1, no_wrap=True)
    t.add_column("%", justify="right")
    t.add_column("", no_wrap=True)
    counts = []
    k = 0
    for lo, hi in zip(edges, edges[1:]):
        c = 0
        while k < n and lats[k] < hi:
            c += 1
            k += 1
        counts.append((lo, hi, c))
    top = max(c for _, _, c in counts) or 1
    for lo, hi, c in counts:
        if not c:
            continue
        rng = f"{fmt_us(lo) if lo else '0'} – {fmt_us(hi)}"
        mark = []
        if lo <= p50 < hi:
            mark.append("← p50")
        if lo <= p99 < hi:
            mark.append("← p99")
        hot = "← p99" in mark
        t.add_row(rng, Text("█" * max(1 if c else 0, round(c / top * 30)), style=TH["bad"] if hot else TH["accent"]),
                  f"{c / n * 100:.0f}%" if c / n >= 0.01 else "<1%", Text(" ".join(mark), style=f"bold {TH['bad'] if hot else TH['fg']}"))
    return panel(t, "How latency is distributed")


def dominant(q, wcpu, k):
    vals = dict(zip(PARTS, (q or 0, wcpu or 0, k or 0)))
    total = sum(vals.values())
    if not total:
        return Text("")
    p = max(vals, key=vals.get)
    return Text(f"{vals[p] / total * 100:3.0f}% {PART_LABEL[p]}", style=f"bold {TH[p]}")


def legend():
    t = Text()
    for p in PARTS:
        t.append("■", style=TH[p])
        t.append(f"{PART_LABEL[p]} ", style=TH["dim"])
    return t


def stacked_bar(q, wcpu, k, width):
    total = (q or 0) + (wcpu or 0) + (k or 0)
    t = Text()
    if not total:
        return t
    used = 0
    for p, v in zip(PARTS, (q, wcpu, k)):
        n = min(round((v or 0) / total * width), width - used)
        t.append("█" * n, style=TH[p])
        used += n
    return t


# ---------------------------------------------------------------- panels


def panel(body, title):
    return Panel(body, title=Text(f" {title} ", style=TH["title"]), title_align="left",
                 box=box.SQUARE, border_style=TH["panel"], style=f"{TH['fg']} on {TH['bg']}",
                 padding=(0, 1))


def header(s):
    t = Text(style=f"on {TH['bg']}")
    t.append(" ● ", style=TH["dim"] if s.done else TH["bad"])
    t.append("µblame ", style=TH["title"])
    t.append("  ")
    t.append("EXITED" if s.done else "LIVE", style=TH["dim"] if s.done else f"bold {TH['bad']}")
    t.append(f"  {time.monotonic() - s.start:.0f}s", style=TH["dim"])
    t.append("   target ", style=TH["dim"])
    t.append(f"pid {s.pid or '?'}", style=TH["accent"])
    t.append(f"   ·   {len(s.msgs):,} msgs · {s.samples} samples · {s.syscalls:,} syscalls", style=TH["dim"])
    if s.paused:
        t.append("   ⏸ PAUSED", style=f"bold {TH['accent']}")
    return t


def kv(t, key, val, style=None, width=9):
    t.append(f"{key:<{width}}", style=TH["dim"])
    t.append(f"{val}", style=style or TH["fg"])


def now_panel(s):
    t = Text()
    lats = sorted(m[1] for m in s.msgs)
    if not lats:
        if s.done:
            t.append("no messages received\n\n", style=f"bold {TH['accent']}")
            d = s.last_sample or {}
            if d.get("syscall_count", 0) < 20:
                t.append(f"the target made {d.get('syscall_count', 0)} syscalls: did the command start?\n"
                         "check the path after --\n\n", style=TH["accent"])
            t.append("producer started first, in the same directory?\n"
                     "a producer has no messages to measure (only syscalls)\n"
                     "shm and cpu-intensive have no timestamped packets to read", style=TH["dim"])
        else:
            t.append("waiting for messages…", style=TH["dim"])
        return panel(t, "Now")
    p50, p99, p999 = pct(lats, 0.5), pct(lats, 0.99), pct(lats, 0.999)
    big = f"bold {TH['bad'] if p99 > 1000 else TH['good']}"
    t.append("LATENCY  ", style=TH["dim"])
    t.append(f"{len(lats):,} messages\n", style=TH["dim"])
    for name, v, st in (("p50", p50, "bold"), ("p99", p99, big), ("p99.9", p999, TH["fg"]), ("max", lats[-1], TH["fg"])):
        t.append(f"  {name:<6}", style=TH["dim"])
        t.append(f"{fmt_us(v):>10}\n", style=st)
    t.append("\n")
    have = [m for m in s.msgs if m[2] is not None]
    if have:
        sums = [sum(m[2 + k] or 0 for m in have) for k in range(3)]
        tot = sum(sums) or 1
        t.append("WHY  ", style=TH["dim"])
        t.append("(share of the latency, avg per message)\n", style=TH["dim"])
        words = {"queued": "waiting in the queue", "wait_cpu": "waiting for a CPU", "kernel": "kernel delivery"}
        for p, v in zip(PARTS, sums):
            share = v / tot * 100
            t.append(f"  {'█' * round(share / 5):<20}", style=TH[p])
            t.append(f" {share:5.1f}%  ", style=f"bold {TH[p]}")
            t.append(f"{words[p]:<21}", style=f"bold {TH[p]}" if share >= 50 else TH["fg"])
            t.append(f"{fmt_us(v / len(have)):>9}\n", style=TH["dim"])
        main = max(range(3), key=lambda k: sums[k])
        if s.findings:  # D's top finding is the verdict (the TUI has no logic of its own)
            t.append("  µblame ", style=TH["dim"])
            t.append(f"{finding_verdict(s.findings[0])}\n", style=f"bold {TH['bad']}")
        elif diagnosed(s):  # --diagnose ran to the end and found nothing
            t.append("  µblame ", style=TH["dim"])
            t.append("no findings: nothing to fix\n", style=f"bold {TH['good']}")
        else:  # before the findings: the TUI's own guess, from the split alone
            verdict = {"queued": "→ the consumer is too slow for the feed",
                       "wait_cpu": "→ another task is taking the consumer's CPU",
                       "kernel": "→ time goes in the kernel / socket path"}[PARTS[main]]
            if PARTS[main] == "wait_cpu":
                cov = (s.last_sample or {}).get("culprit_attributed_pct")
                if cov is not None and cov < 50:
                    verdict = "→ waiting for a CPU, no task explains it (quota?)"
            t.append("  live ", style=TH["dim"])
            t.append(f"{verdict}\n", style=f"bold {TH[PARTS[main]]}")
        t.append("\n")
    d = s.last_sample or {}
    if d:
        t.append("SYSCALLS ", style=TH["dim"])
        t.append(f"{d.get('syscall_count', 0):,}", style=TH["fg"])
        t.append(f" (errors {d.get('syscall_errors', 0)}) in the last Sample\n", style=TH["dim"])
        h = d.get("syscall_duration_histogram", [])
        if h:
            t.append("  <10µs  <100µs  <1ms  <10ms  ≥10ms\n", style=TH["dim"])
            t.append("  " + "".join(f"{v:<{w}}" for v, w in zip(h, (7, 8, 6, 7, 6))) + "\n")
        ps = d.get("per_syscall")
        if ps:
            top = sorted(ps.items(), key=lambda kv: -kv[1].get("count", 0))[:4]
            t.append("  top ", style=TH["dim"])
            t.append(" · ".join(f"{k} {v.get('count', 0):,}" for k, v in top) + "\n")
        if "cpu_percent" in d:
            t.append("CPU      ", style=TH["dim"])
            t.append(f"{d['cpu_percent']:.0f}%", style=f"bold {TH['accent']}")
            t.append(f"  switches {d.get('context_switches', 0):,} ", style=TH["fg"])
            t.append(f"(vol {d.get('voluntary_switches', 0):,} · invol ", style=TH["dim"])
            t.append(f"{d.get('involuntary_switches', 0):,}", style=TH["bad"] if d.get("involuntary_switches") else TH["dim"])
            t.append(f")  migrations {d.get('cpu_migrations', 0):,}\n", style=TH["dim"])
        if "bpf_ns_per_message" in d:
            t.append("COST     ", style=TH["dim"])
            t.append(f"{d['bpf_ns_per_message'] / 1e3:.2f}µs", style=TH["accent"])
            t.append(" of BPF per message\n", style=TH["dim"])
        if d.get("undecoded_reads") or d.get("ringbuf_drops"):
            t.append("LOST     ", style=TH["dim"])
            t.append(f"undecoded {d.get('undecoded_reads', 0)}  drops {d.get('ringbuf_drops', 0)}\n")
    return panel(t, "Now")


def culprit_panel(s):
    if not s.culprits:
        on = s.last_sample is not None and "top_culprits" in s.last_sample
        if on:
            msg = "nobody took the consumer's core\n(no CPU waits to attribute)"
        elif s.last_sample is None:
            msg = "waiting for the first Sample…"
        else:
            msg = "culprit attribution is off\n(run with --culprit, --all or --tui)"
        return panel(Text(msg, style=TH["dim"]), "Culprits")
    t = Table(box=None, expand=True, show_edge=False, pad_edge=False, header_style=TH["dim"])
    t.add_column("WHO HELD THE CPU", no_wrap=True)
    t.add_column("MSGS", justify="right")
    t.add_column("RAN", justify="right")
    t.add_column("SHARE", ratio=1, no_wrap=True)
    total = sum(s.culprit_us.values()) or 1
    for comm, n in s.culprits.most_common(4):
        share = s.culprit_us[comm] / total
        t.add_row(Text(comm, style=TH["accent"]), str(n), fmt_us(s.culprit_us[comm]),
                  Text("█" * max(1, round(share * 12)), style=TH["wait_cpu"]))
    body = [t]
    d = s.last_sample or {}
    if "culprit_attributed_pct" in d:
        cov = d["culprit_attributed_pct"]
        g = Text("\ncoverage ", style=TH["dim"])
        g.append("█" * round(cov / 5), style=TH["good"] if cov >= 50 else TH["accent"])
        g.append("░" * (20 - round(cov / 5)), style=TH["panel"])
        g.append(f" {cov:.0f}% of wait cpu", style=TH["fg"])
        have = [m for m in s.msgs if m[2] is not None]
        tot = sum((m[2] or 0) + (m[3] or 0) + (m[4] or 0) for m in have) or 1
        wait_share = sum(m[3] or 0 for m in have) / tot * 100
        if wait_share < 10:
            g.append(f"\n→ waiting for a CPU is only {wait_share:.1f}% of the latency: nothing to fix here",
                     style=TH["dim"])
        elif cov < 50:
            g.append("\n→ mostly not contention: quota throttling?", style=TH["accent"])
        body.append(g)
    return panel(Group(*body), "Culprits")


def slowest_panel(s, rows, detail=False):
    t = Table(box=None, expand=True, show_edge=False, pad_edge=False, header_style=TH["dim"])
    t.add_column("SYMBOL", no_wrap=True)
    t.add_column("LATENCY", justify="right", no_wrap=True)
    t.add_column(legend(), no_wrap=True)
    t.add_column("MOSTLY", no_wrap=True)
    if detail:
        t.add_column("QUEUED", justify="right", no_wrap=True)
        t.add_column("WAIT CPU", justify="right", no_wrap=True)
        t.add_column("KERNEL", justify="right", no_wrap=True)
    t.add_column("CULPRIT", no_wrap=True)
    for r in s.slowest[:rows]:
        row = [Text(r[5], style=TH["accent"]), Text(fmt_us(r[1]), style="bold"),
               stacked_bar(r[2], r[3], r[4], 24), dominant(r[2], r[3], r[4])]
        if detail:
            row += [fmt_us(r[2]), fmt_us(r[3]), fmt_us(r[4])]
        t.add_row(*row, r[6])
    return panel(t, "Slowest messages · what each one was waiting for")


def slowest_compact(s, rows):
    """The Overview's narrow right column: symbol, latency and the part that dominated.
    The bar and culprit live on page 2 (slowest_panel detail) and in the Culprits panel."""
    t = Table(box=None, expand=True, show_edge=False, pad_edge=False, header_style=TH["dim"])
    t.add_column("SYMBOL", no_wrap=True, overflow="ellipsis")
    t.add_column("LATENCY", justify="right", no_wrap=True)
    t.add_column("MOSTLY", no_wrap=True, overflow="ellipsis")
    for r in s.slowest[:rows]:
        t.add_row(Text(r[5], style=TH["accent"]), Text(fmt_us(r[1]), style="bold"),
                  dominant(r[2], r[3], r[4]))
    return panel(t, "Slowest messages")


# Findings whose `fix` is a command a person can run; any other kind (slow_consumer,
# #55) gets advice: it is shown as text, never behind a `$` prompt.
COMMAND_FIXES = ("cpu_contention", "cpu_quota_throttling")


def who(c):
    """Culprit group: `comm (pid)`, or `comm (pids a, b)` once D groups by comm (#49)."""
    pids = c.get("pids") or []
    if len(pids) > 1:
        return f"{c.get('comm')} (pids {', '.join(str(p) for p in pids)})"
    return f"{c.get('comm')} ({c.get('pid')})"


def diagnosed(s):
    """Did --diagnose run to the end? It prints `fix_ranking` just before the findings and
    implies --sched and --per-syscall (#54); --rank alone has neither in its Samples."""
    d = s.last_sample or {}
    return s.done and s.ranking is not None and "cpu_percent" in d and "per_syscall" in d


def finding_verdict(e):
    """One line for the Now panel, from D's finding (no diagnosis logic here)."""
    kind = e.get("finding", "finding")
    c = e.get("culprit") or {}
    sc = e.get("syscall") or {}
    if kind == "cpu_contention" and c:
        n = len(c.get("pids") or [])
        where = f" CPU {e['cpu']}" if e.get("cpu") is not None else " CPU"
        return f"▲ {c.get('comm')}{f' ×{n}' if n > 1 else ''} takes its{where}"
    if kind == "cpu_quota_throttling":
        return "▲ throttled by its own CPU quota (cgroup)"
    if kind == "slow_consumer":
        name = f": {sc['name']}" if sc.get("name") else ""
        return f"▲ slow consumer{name} on the message path"
    return f"▲ {kind}"


def impact_badge(t, imp):
    grade = imp.get("grade")
    if not grade:
        return
    style = {"high": f"bold {TH['bg']} on {TH['bad']}", "medium": f"bold {TH['bg']} on {TH['accent']}"}
    t.append("  ")
    t.append(f" {grade.upper()} ", style=style.get(grade, f"bold {TH['fg']} on {TH['panel']}"))
    if imp.get("gain_pct") is not None:
        t.append(f" −{imp['gain_pct']:.0f}% p99", style=TH["good"])


def short_paths(cmd):
    """A cgroup file in a fix, as the panel shows the cgroup: `…/<cgroup>/cpu.max`. Screen only:
    agent_loop.py applies the `fix` from the JSON."""
    return re.sub(r"/sys/fs/cgroup/\S+", lambda m: "…/" + "/".join(m.group(0).rsplit("/", 2)[-2:]), cmd)


def diagnosis_panel(s):
    out = []
    compact = len(s.findings) > 1  # several causes (#57): what, its share, the fix, the p99
    for e in s.findings:
        c = e.get("culprit") or {}
        ev = e.get("evidence") or {}
        kind = e.get("finding", "finding")
        t = Text()
        t.append("▲ ", style=TH["bad"])
        t.append(kind, style=f"bold {TH['accent']}")
        impact_badge(t, e.get("impact") or {})
        if compact and ev.get("wait_share_pct") is not None:
            t.append(f"  {ev['wait_share_pct']:.0f}% of the wait", style=f"bold {TH['fg']}")
        elif e.get("cpu") is not None:
            t.append(f"  cpu {e['cpu']}", style=TH["dim"])
        if c:
            t.append(f"  {who(c)}", style="bold")
        sc = e.get("syscall") or {}
        if sc.get("name"):  # slow_consumer (#55): the syscall on the message path
            t.append("\n  syscall ", style=TH["dim"])
            t.append(sc["name"], style=f"bold {TH['accent']}")
            if sc.get("per_message") is not None:
                t.append(f"  {sc['per_message']:g} per message", style=TH["fg"])
            if sc.get("slow_calls") is not None:
                t.append(f" · {sc['slow_calls']:,} slow calls", style=TH["dim"])
        cg = e.get("cgroup") or {}
        if cg.get("cpu_max") and not compact:
            parts = cg["cpu_max"].split()
            human = cg["cpu_max"]
            if len(parts) == 2 and parts[0] != "max":
                q, per = int(parts[0]), int(parts[1])
                human = f"{q / 1000:g}ms every {per / 1000:g}ms = {q / per * 100:g}% of one CPU"
            t.append("\n  cgroup quota ", style=TH["dim"])
            t.append(human, style=f"bold {TH['accent']}")
            t.append(f"\n  …/{cg.get('path', '').rsplit('/', 1)[-1]}", style=TH["dim"])
        facts = []
        if ev.get("wait_share_pct") is not None:  # two causes in one run (#57): this one's share
            facts.append(f"{ev['wait_share_pct']:.0f}% of the wait")
        if ev.get("wait_cpu_share_pct") is not None:
            facts.append(f"wait cpu {ev['wait_cpu_share_pct']:.0f}% of latency")
        if ev.get("queued_share_pct") is not None:
            facts.append(f"queued {ev['queued_share_pct']:.0f}% of latency")
        if ev.get("culprit_attributed_pct") is not None:
            facts.append(f"culprit explains {ev['culprit_attributed_pct']:.0f}%")
        if facts and not compact:
            t.append("\n  " + " · ".join(facts), style=TH["dim"])
        full = None  # the fix as D gave it, when the panel shows a shortened form
        if e.get("fix"):
            # a grid, so a long command or advice wraps under itself and not at column 0
            g = Table.grid()
            g.add_column(no_wrap=True)
            g.add_column()
            if kind in COMMAND_FIXES:
                for cmd in e["fix"].split("; "):  # one command per pid (#49)
                    g.add_row(Text("  $ ", style=TH["dim"]), Text(short_paths(cmd), style=f"bold {TH['good']}"))
                if short_paths(e["fix"]) != e["fix"]:
                    full = e["fix"]
            else:  # advice, not a command (#55)
                g.add_row(Text("  advice ", style=TH["dim"]), Text(e["fix"], style=TH["good"]))
            out += [t, g]
            t = Text()
        exp = e.get("expected_p99_us")
        if exp and not (compact and exp.get("after") is None):  # the badge already gives the gain
            after = fmt_us(exp.get("after")) if exp.get("after") is not None else "lower (not estimated)"
            t.append(f"\n  p99 {fmt_us(exp.get('before'))} → {after}", style=TH["good"])
            t.append(f" ({e.get('confidence', '')})", style=TH["dim"])
            if ev.get("explained_pct") is not None and not compact:
                t.append(f"  explains {ev['explained_pct']:.0f}% of p99", style=TH["dim"])
        bd = ev.get("breakdown_p99_us")
        if bd and not compact:  # where the slowest messages' time went (#52)
            t.append("\n  p99 msgs ", style=TH["dim"])
            t.append(" · ".join(f"{PART_LABEL.get(k, k)} {fmt_us(bd[k])}" for k in PARTS if k in bd),
                     style=TH["dim"])
        cross = []  # second, independent measurements (#56, #58)
        sched = ev.get("sched") or {}
        if sched:
            short = {"cpu_percent": "cpu %", "voluntary": "vol", "involuntary": "invol", "migrations": "migr",
                     "voluntary_per_message": "vol/msg"}
            items = [f"{short.get(k, k.replace('_', ' '))} {v:g}" if isinstance(v, (int, float)) else f"{k} {v}"
                     for k, v in sched.items() if v is not None]
            if items:
                cross.append("sched " + " ".join(items))
        obs = ev.get("observer") or {}
        if obs:
            o = "µblame"
            if obs.get("ns_per_message") is not None:
                o += f" {fmt_us(obs['ns_per_message'] / 1e3)}/msg"
            if obs.get("share_of_latency_pct") is not None:
                o += f" ({obs['share_of_latency_pct']:g}% of latency)"
            if o != "µblame":
                cross.append(o)
        if cross and not compact:
            t.append("\n  " + " · ".join(cross), style=TH["dim"])
        if t.plain:
            out.append(t[1:] if t.plain.startswith("\n") else t)
        if full:  # one line, cut at the panel edge rather than broken inside a word
            line = Text("  full ", style=TH["dim"], no_wrap=True, overflow="ellipsis")
            line.append(full, style=TH["good"])
            out.append(line)
    r = s.ranking
    # With impact grades (#53) the findings already say what each fix buys.
    if r is not None and not any("impact" in e for e in s.findings):
        t = Text()
        if diagnosed(s) and not s.findings:
            t.append("✓ no findings", style=f"bold {TH['good']}")
            t.append(" (--diagnose, end of run)\n", style=TH["dim"])
        t.append("FIX RANKING ", style=TH["dim"])
        t.append(f"p99 now {fmt_us(r.get('p99_us'))}", style=TH["fg"])
        fixes = r.get("fixes") or []
        if not fixes:
            t.append("\n  nothing to fix: nobody held the consumer's CPU;\n  the latency is its own pace (queued)",
                     style=TH["good"])
        for i, f in enumerate(fixes[:3], 1):
            gain = f.get("gain_pct")
            t.append(f"\n  {i}. {f.get('fix', '?')}", style=TH["fg"])
            t.append(f"\n     → p99 {fmt_us(f.get('p99_after_us'))}", style=TH["good"])
            if gain is None:
                t.append("  –", style=TH["dim"])
                continue
            t.append(f"  −{gain:.0f}%", style=f"bold {TH['good'] if gain >= 5 else TH['dim']}")
            if gain < 5:
                t.append("  not worth it", style=TH["dim"])
        out.append(t)
    if not out and not s.done:
        out = [Text("findings at the end of the run\n(-d or target exit; Ctrl-C would end the TUI too)",
                    style=TH["dim"])]
    elif not out:
        out = [Text("findings (--diagnose) and the fix ranking (--rank)\nland here; --tui turns them on",
                    style=TH["dim"])]
    return panel(Group(*out), "Diagnosis & fixes")


def loop_panel(s):
    """The agent loop (tools/agent_loop.py --tui): what the agent proposed, the allowlist
    decision, then p99 before / predicted / measured and the verdict, all from its JSON lines."""
    t = Text()
    p, v = s.proposal or {}, s.verdict or {}
    t.append("AGENT ", style=TH["dim"])
    t.append(p.get("agent") or v.get("agent") or "scripted", style=f"bold {TH['accent']}")
    t.append(" proposes, for ", style=TH["dim"])
    t.append(f"▲ {p.get('finding') or v.get('finding', '?')}", style=f"bold {TH['accent']}")
    cmds = [c for c in (p.get("fix") or v.get("fix") or "").split("; ") if c]
    heads = {c.rsplit(" ", 1)[0] for c in cmds}
    if len(cmds) > 1 and len(heads) == 1 and all(c.rsplit(" ", 1)[-1].isdigit() for c in cmds):
        # one taskset per pid (#49): one line, the pids after it
        cmds = [f"{heads.pop()} <pid>   pids {', '.join(c.rsplit(' ', 1)[1] for c in cmds)}"]
    for cmd in cmds:
        t.append("\n  $ ", style=TH["dim"])
        t.append(cmd, style=f"bold {TH['fg']}")
    allowed = p.get("allowed", True if v else None)
    if allowed is not None:
        t.append("\n  allowlist ", style=TH["dim"])
        t.append("✓ " if allowed else "✗ ", style=TH["good"] if allowed else TH["bad"])
        t.append(p.get("decision") or "applied", style=TH["good"] if allowed else TH["bad"])
    if v.get("also_moved"):
        t.append(f"  (+ {', '.join(map(str, v['also_moved']))}, not estimated)", style=TH["dim"])
    if not v:
        t.append("\n\n  rerun after the fix: µblame judges next", style=TH["dim"])
        return panel(t, "Agent loop · the agent acts, µblame judges")
    verdict = v.get("verdict", "?")
    good = verdict == "FIXED"
    t.append("\n  ")
    t.append(f" {verdict} ", style=f"bold {TH['bg']} on {TH['good'] if good else TH['bad']}")
    if v.get("gain_pct") is not None:
        t.append(f"  p99 −{v['gain_pct']:.0f}%", style=f"bold {TH['good'] if good else TH['fg']}")
    left = v.get("findings_left")
    if left is not None:
        t.append("   no findings left" if not left else f"   findings left: {', '.join(left)}", style=TH["dim"])
    rows = [("p99 before", v.get("p99_before_us"), TH["bad"]),
            ("predicted", v.get("p99_estimated_us"), TH["accent"]),
            ("measured", v.get("p99_after_us"), TH["good"])]
    top = max((x for _, x, _ in rows if x), default=1) or 1
    for name, x, st in rows:
        t.append(f"\n  {name:<11}", style=TH["dim"])
        t.append(f"{fmt_us(x):>9}  ", style=f"bold {st}")
        if x:
            t.append("█" * max(1, round(x / top * 28)), style=st)
        elif name == "predicted":
            t.append("not estimated", style=TH["dim"])
    return panel(t, "Agent loop · the agent acts, µblame judges")


def footer(s):
    t = Text(style=f"on {TH['bg']}")
    for i, name in ((1, "Overview"), (2, "Messages"), (3, "Help")):
        if s.page == i:
            t.append(f" {i} {name} ", style=f"bold {TH['bg']} on {TH['accent']}")
        else:
            t.append(f" {i} {name} ", style=TH["dim"])
    t.append(" │", style=TH["panel"])
    for k, what in (("space", "pause"), ("t", "theme"), ("q", "quit")):
        t.append(f" {k} ", style=f"bold {TH['accent']}")
        t.append(f"{what}  ", style=TH["dim"])
    t.append("│", style=TH["panel"])
    t.append(f"   theme {TH['name']}", style=TH["dim"])
    return t


HELP = """[b]µblame[/b] explains why each message was slow. It reads the producer's timestamp
from every packet in the kernel (eBPF) and splits the latency into three parts:

  [b]queued[/b]    the message waited in the socket while the consumer was busy
  [b]wait cpu[/b]  the consumer was ready to run, but another task held its core
  [b]kernel[/b]    delivery through the kernel and the wakeup

[b]How to read the Overview[/b]   top-left to bottom-right: how bad → why → who → what to do
  Message latency   each message's latency over time; the strip below shows which
                    part dominated at each moment (red = waiting for a CPU)
  Now               p50 / p99, the split in %, the required syscall histogram, the cost
  Distribution      how many messages fell in each latency range, with p50 / p99
  Culprits          who ran on the consumer's core while it waited, and how much of
                    the wait they explain (low coverage = not contention, e.g. a quota)
  Slowest messages  the worst messages, each with its breakdown bar
  Diagnosis & fixes the finding, the command that fixes it, and the p99 it buys

[b]Messages[/b] (2)  the 40 slowest messages

Keys: 1 2 3 pages · space pause · t theme (amber, nord, mono) · q quit"""


def render(s):
    with s.lock:
        lay = Layout()
        if s.page == 3:
            bodies = [Layout(panel(Text.from_markup(HELP), "Help"))]
        elif s.page == 2:
            bodies = [Layout(slowest_panel(s, rows=40, detail=True))]
        else:
            top = Layout(name="top", size=19)
            top.split_row(Layout(panel(LatencyChart(s, 17), "Message latency over time"), ratio=3),
                          Layout(now_panel(s), ratio=2, minimum_size=62))
            mid = Layout(name="mid", size=11)
            mid.split_row(Layout(distribution_panel(s), ratio=3),
                          Layout(culprit_panel(s), ratio=2))
            bot = Layout(name="bot")
            # the diagnosis (or the agent loop in its place) is the headline: it gets the
            # left and most of the row; the slowest messages are a narrow list beside it
            loop = s.proposal is not None or s.verdict is not None
            bot.split_row(Layout(loop_panel(s) if loop else diagnosis_panel(s), ratio=4),
                          Layout(slowest_compact(s, rows=8), ratio=1, minimum_size=36))
            bodies = [top, mid, bot]
        lay.split_column(Layout(header(s), size=1), *bodies, Layout(footer(s), size=1))
        # no outer Panel: its blank top/bottom lines pushed the key bar off the screen
        return Styled(lay, f"on {TH['bg']}")


# ---------------------------------------------------------------- io


def reader(stream, s, replay, speed):
    prev_ts = None
    for line in stream:
        line = line.strip()
        if not line:
            continue
        try:
            d = json.loads(line)
        except json.JSONDecodeError:
            continue
        if replay and d.get("event") == "message":
            ts = d.get("ts_ns")
            if prev_ts is not None and ts is not None:
                time.sleep(min(max(ts - prev_ts, 0) / 1e9 / speed, 0.5))
            prev_ts = ts
        s.feed(d)
    with s.lock:
        s.done = True


_tty_saved = None


def open_tty():
    """Keys come from the terminal: stdin is the JSON stream."""
    global _tty_saved
    try:
        import termios
        import tty as ttymod

        f = open("/dev/tty", "rb", buffering=0)
        _tty_saved = termios.tcgetattr(f)
        ttymod.setcbreak(f)
        return f
    except (OSError, ImportError):
        return None


def restore_tty(f):
    if f and _tty_saved is not None:
        import termios

        termios.tcsetattr(f, termios.TCSADRAIN, _tty_saved)
        f.close()


def keys(f, s, quit_ev):
    global TH
    while not quit_ev.is_set():
        try:
            ch = f.read(1)
        except OSError:
            return
        if not ch:
            return
        with s.lock:
            if ch in (b"q", b"Q"):
                quit_ev.set()
            elif ch == b" ":
                s.paused = not s.paused
            elif ch in (b"t", b"T"):
                s.theme_i += 1
                TH = THEMES[s.theme_i % len(THEMES)]
            elif ch in (b"1", b"2", b"3"):
                s.page = int(ch)
            elif ch == b"?":
                s.page = 3 if s.page != 3 else 1


def main():
    global TH
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("file", nargs="?", help="µblame JSON lines (default: stdin)")
    ap.add_argument("--replay", action="store_true", help="pace a recorded file by its message timestamps")
    ap.add_argument("--speed", type=float, default=0.05, help="replay speed factor (default 0.05 = 20x slower)")
    ap.add_argument("--once", action="store_true", help="read everything, print one frame, exit")
    ap.add_argument("--page", type=int, default=1, choices=(1, 2, 3), help="page for --once")
    ap.add_argument("--theme", choices=[t["name"] for t in THEMES], default="amber")
    args = ap.parse_args()
    TH = next(t for t in THEMES if t["name"] == args.theme)

    stream = open(args.file) if args.file else sys.stdin
    s = State()
    s.page = args.page
    s.theme_i = THEMES.index(TH)
    if args.once:
        reader(stream, s, False, 1)
        Console().print(render(s), height=44)
        return
    threading.Thread(target=reader, args=(stream, s, args.replay, args.speed), daemon=True).start()
    quit_ev = threading.Event()
    tty = open_tty()
    if tty:
        threading.Thread(target=keys, args=(tty, s, quit_ev), daemon=True).start()
    try:
        with Live(render(s), refresh_per_second=10, screen=True) as live:
            frame = render(s)
            while not quit_ev.is_set():
                if not s.paused or s.page == 3:
                    frame = render(s)
                live.update(frame)
                time.sleep(0.1)
    except KeyboardInterrupt:
        pass
    finally:
        restore_tty(tty)


if __name__ == "__main__":
    main()

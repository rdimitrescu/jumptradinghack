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
                self.findings.append(d)
                del self.findings[:-4]
            elif ev == "fix_ranking":
                self.ranking = d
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
            yield Segment("▀", Style(color=TH[d])) if d else Segment(" ")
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


class Heatmap:
    """Latency (log rows) x time (columns), colour = number of messages."""

    def __init__(self, s, height):
        self.s, self.height = s, height

    def __rich_console__(self, console, options):
        s = self.s
        ylab = 9
        w = max(10, options.max_width - ylab)
        rows = max(3, self.height - 1)
        dim = Style(color=TH["dim"])
        if not s.msgs:
            yield Text("", style=TH["dim"])
            return
        lats = [m[1] for m in s.msgs]
        lo, hi = max(min(lats), 0.1), max(max(lats), 0.2)
        llo, lhi = math.log10(lo), math.log10(hi * 1.0001)
        rng = max(lhi - llo, 1e-9)
        t0 = s.msgs[0][0]
        span = max(s.msgs[-1][0] - t0, 1)
        cells = [[0] * w for _ in range(rows)]
        for m in s.msgs:
            x = min(w - 1, int((m[0] - t0) / span * w))
            y = rows - 1 - min(rows - 1, int((math.log10(max(m[1], lo)) - llo) / rng * rows))
            cells[y][x] += 1
        peak = max(max(r) for r in cells) or 1
        ramp = TH["heat"]
        for r in range(rows):
            lab = fmt_us(10 ** (lhi - (r + 0.5) / rows * rng)) if r in (0, rows // 2, rows - 1) else ""
            yield Segment(f"{lab:>{ylab - 1}} ", dim)
            for c in cells[r]:
                if not c:
                    yield Segment("·" if r == rows - 1 else " ", Style(color=ramp[1]))
                    continue
                level = 1 + int((len(ramp) - 2) * math.sqrt(c / peak))
                yield Segment("█", Style(color=ramp[min(level, len(ramp) - 1)]))
            yield Segment("\n")
        yield Segment(" " * ylab + "log latency × time · brighter = more messages", dim)
        yield Segment("\n")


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
    for i, name in ((1, "Overview"), (2, "Messages"), (3, "Help")):
        if s.page == i:
            t.append(f" {i} {name} ", style=f"bold {TH['bg']} on {TH['accent']}")
        else:
            t.append(f" {i} {name} ", style=TH["dim"])
    t.append("   ")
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
                t.append(f"target made {d.get('syscall_count', 0)} syscalls:\ndid the command start?\n"
                         "check the path after --\n\n", style=TH["accent"])
            t.append("producer started first,\nsame directory?\nshm has no syscall to read.", style=TH["dim"])
        else:
            t.append("waiting for messages…", style=TH["dim"])
        return panel(t, "Now")
    p99 = pct(lats, 0.99)
    t.append("LATENCY\n", style=TH["dim"])
    kv(t, "  p50", f"{fmt_us(pct(lats, 0.5)):<10}", width=6)
    kv(t, "p99", fmt_us(p99), f"bold {TH['bad'] if p99 > 1000 else TH['good']}", width=5)
    t.append("\n")
    kv(t, "  max", f"{fmt_us(lats[-1]):<10}", width=6)
    kv(t, "msgs", f"{len(lats):,}", width=5)
    t.append("\n\n")
    have = [m for m in s.msgs if m[2] is not None]
    if have:
        sums = [sum(m[2 + k] or 0 for m in have) for k in range(3)]
        tot = sum(sums) or 1
        t.append("WHERE THE TIME WENT\n", style=TH["dim"])
        for p, v in zip(PARTS, sums):
            share = v / tot * 100
            bar = "█" * round(share / 10) if share >= 5 else "▏"
            t.append(f"  {bar:<10}", style=TH[p])
            t.append(f" {PART_LABEL[p]:<9}{share:5.1f}%\n", style=f"bold {TH[p]}" if share >= 50 else TH["fg"])
        t.append("\n")
    d = s.last_sample or {}
    if d:
        t.append("SYSCALLS ", style=TH["dim"])
        t.append(f"{d.get('syscall_count', 0):,}", style=TH["fg"])
        t.append(f"  err {d.get('syscall_errors', 0)}\n", style=TH["dim"])
        h = d.get("syscall_duration_histogram", [])
        if h:
            t.append("  <10µ <100µ <1m <10m ≥10m\n", style=TH["dim"])
            t.append("  " + " ".join(f"{v:>4}" for v in h) + "\n")
        if "bpf_ns_per_message" in d:
            t.append("COST     ", style=TH["dim"])
            t.append(f"{d['bpf_ns_per_message'] / 1e3:.2f}µs", style=TH["accent"])
            t.append(" BPF/msg\n", style=TH["dim"])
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
        if cov < 50:
            g.append("\n→ mostly not contention: quota throttling?", style=TH["accent"])
        body.append(g)
    return panel(Group(*body), "Culprits")


def slowest_panel(s, rows):
    t = Table(box=None, expand=True, show_edge=False, pad_edge=False, header_style=TH["dim"])
    for col, j in (("SYMBOL", "left"), ("LATENCY", "right"), ("QUEUED", "right"),
                   ("WAIT CPU", "right"), ("KERNEL", "right"), ("BREAKDOWN", "left"), ("CULPRIT", "left")):
        t.add_column(col, justify=j, no_wrap=True, ratio=3 if col == "BREAKDOWN" else None)
    for r in s.slowest[:rows]:
        t.add_row(Text(r[5], style=TH["accent"]), Text(fmt_us(r[1]), style="bold"), fmt_us(r[2]),
                  fmt_us(r[3]), fmt_us(r[4]), stacked_bar(r[2], r[3], r[4], 26), r[6])
    return panel(t, "Slowest messages")


def diagnosis_panel(s):
    out = []
    for e in s.findings:
        c = e.get("culprit") or {}
        ev = e.get("evidence") or {}
        t = Text()
        t.append("▲ ", style=TH["bad"])
        t.append(e.get("finding", "finding"), style=f"bold {TH['accent']}")
        if "cpu" in e:
            t.append(f"  cpu {e['cpu']}", style=TH["dim"])
        if c:
            t.append(f"  {c.get('comm')} ({c.get('pid')})", style="bold")
        facts = []
        if "wait_cpu_share_pct" in ev:
            facts.append(f"wait cpu {ev['wait_cpu_share_pct']:.0f}% of latency")
        if "culprit_attributed_pct" in ev:
            facts.append(f"culprit explains {ev['culprit_attributed_pct']:.0f}%")
        if facts:
            t.append("\n  " + " · ".join(facts), style=TH["dim"])
        if e.get("fix"):
            t.append("\n  $ ", style=TH["dim"])
            t.append(e["fix"], style=f"bold {TH['good']}")
        exp = e.get("expected_p99_us")
        if exp:
            t.append(f"\n  p99 {fmt_us(exp.get('before'))} → {fmt_us(exp.get('after'))}", style=TH["good"])
            t.append(f" ({e.get('confidence', '')})", style=TH["dim"])
        out.append(t)
    r = s.ranking
    if r is not None:
        t = Text()
        t.append("FIX RANKING ", style=TH["dim"])
        t.append(f"p99 now {fmt_us(r.get('p99_us'))}", style=TH["fg"])
        fixes = r.get("fixes") or []
        if not fixes:
            t.append("\n  nothing to fix: nobody held the consumer's CPU;\n  the latency is its own pace (queued)",
                     style=TH["good"])
        for i, f in enumerate(fixes[:3], 1):
            gain = f.get("gain_pct", 0)
            t.append(f"\n  {i}. {f.get('fix', '?')}", style=TH["fg"])
            t.append(f"\n     → p99 {fmt_us(f.get('p99_after_us'))}", style=TH["good"])
            t.append(f"  −{gain:.0f}%", style=f"bold {TH['good'] if gain >= 5 else TH['dim']}")
            if gain < 5:
                t.append("  not worth it", style=TH["dim"])
        out.append(t)
    if not out:
        out = [Text("findings (--diagnose) and the fix ranking (--rank)\nland here; --tui turns them on",
                    style=TH["dim"])]
    return panel(Group(*out), "Diagnosis & fixes")


def footer(s):
    t = Text(style=f"on {TH['bg']}")
    for k, what in (("1", "overview"), ("2", "messages"), ("3", "help"), ("space", "pause"),
                    ("t", "theme"), ("q", "quit")):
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
  Latency heatmap   where latencies cluster over time (log scale)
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
            bodies = [Layout(slowest_panel(s, rows=40))]
        else:
            top = Layout(name="top", size=16)
            top.split_row(Layout(panel(LatencyChart(s, 14), "Message latency"), ratio=3),
                          Layout(now_panel(s), ratio=1, minimum_size=36))
            mid = Layout(name="mid", size=11)
            mid.split_row(Layout(panel(Heatmap(s, 9), "Latency heatmap"), ratio=3),
                          Layout(culprit_panel(s), ratio=2))
            bot = Layout(name="bot")
            bot.split_row(Layout(slowest_panel(s, rows=8), ratio=3), Layout(diagnosis_panel(s), ratio=2))
            bodies = [top, mid, bot]
        lay.split_column(Layout(header(s), size=1), *bodies, Layout(footer(s), size=1))
        return Panel(lay, box=box.SIMPLE, padding=0, style=f"on {TH['bg']}")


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

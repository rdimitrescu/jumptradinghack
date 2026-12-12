#!/usr/bin/env python3
"""µblame demo TUI (#37): a thin, read-only live view over µblame's JSON lines.

No logic of its own beyond aggregation for display: the product is the CLI and
CI / agents keep reading the same JSON.

Usage:
    sudo ublame --culprit -- ./consumer | tools/tui.py          # live
    tools/tui.py results/scenarios/neighbour-market-data-unix.json --replay
    tools/tui.py FILE --once                                     # final frame, then exit

Panels: latency (rolling p50/p99/max), the breakdown queued / wait_cpu / kernel,
who held the CPU (A3), the slowest messages, the last Sample's syscalls, and any
other event lines (findings, fix ranking, cost) as they arrive.

Needs Python 3 and rich, no root.
"""

import argparse
import collections
import json
import sys
import threading
import time

from rich import box
from rich.console import Console, Group
from rich.layout import Layout
from rich.live import Live
from rich.panel import Panel
from rich.table import Table
from rich.text import Text

WINDOW = 500  # messages in the rolling window
COLORS = {"queued": "yellow", "wait_cpu": "red", "kernel": "cyan"}

# Themes, cycled with "t" (idea borrowed from adbtop). "mono" reads well on a projector.
THEMES = [
    {"name": "default", "header": "bold white on blue", "spark": "magenta",
     "queued": "yellow", "wait_cpu": "red", "kernel": "cyan", "bar": "blue"},
    {"name": "gruvbox", "header": "bold #282828 on #fabd2f", "spark": "#b8bb26",
     "queued": "#d79921", "wait_cpu": "#fb4934", "kernel": "#83a598", "bar": "#458588"},
    {"name": "nord", "header": "bold #2e3440 on #88c0d0", "spark": "#b48ead",
     "queued": "#ebcb8b", "wait_cpu": "#bf616a", "kernel": "#88c0d0", "bar": "#5e81ac"},
    {"name": "mono", "header": "bold black on white", "spark": "white",
     "queued": "bright_black", "wait_cpu": "bold white", "kernel": "white", "bar": "white"},
]
theme = THEMES[0]


def set_theme(i):
    global theme
    theme = THEMES[i % len(THEMES)]
    COLORS.update({k: theme[k] for k in ("queued", "wait_cpu", "kernel")})


def pct(sorted_xs, p):
    if not sorted_xs:
        return 0.0
    return sorted_xs[min(len(sorted_xs) - 1, int(p * (len(sorted_xs) - 1) + 0.5))]


def fmt_us(us):
    if us >= 1e6:
        return f"{us / 1e6:.2f} s"
    if us >= 1e3:
        return f"{us / 1e3:.2f} ms"
    return f"{us:.1f} µs"


class State:
    def __init__(self):
        self.lock = threading.Lock()
        self.window = collections.deque(maxlen=WINDOW)
        self.messages = 0
        self.p99_history = collections.deque(maxlen=60)
        self.lat_history = collections.deque(maxlen=44)  # per message, oldest first
        self.paused = False
        self.help = False
        self.theme_i = 0
        self.slowest = []  # (latency, event), top 5
        self.culprits = collections.Counter()  # comm -> messages
        self.culprit_us = collections.Counter()  # comm -> ran_us
        self.last_sample = None
        self.samples = 0
        self.other_events = collections.deque(maxlen=6)
        self.pid = None
        self.done = False
        self.start = time.monotonic()

    def feed(self, d):
        with self.lock:
            if d.get("event") == "message":
                self._message(d)
            elif "event" in d:
                self.other_events.append(d)
            else:
                self.samples += 1
                self.last_sample = d
                self.pid = d.get("pid", self.pid)
                lat = d.get("message_latency_us")
                if lat and d.get("messages"):
                    self.p99_history.append(lat.get("p99", 0))
                for k in ("fix_ranking", "findings", "diagnosis"):
                    if k in d:
                        self.other_events.append({k: d[k]})

    def _message(self, e):
        self.messages += 1
        self.window.append(e)
        lat = e["latency_us"]
        self.lat_history.append(lat)
        if len(self.slowest) < 5 or lat > self.slowest[-1][0]:
            self.slowest.append((lat, e))
            self.slowest.sort(key=lambda x: -x[0])
            del self.slowest[5:]
        c = e.get("culprit")
        if c and e.get("wait_cpu_us", 0) > 0:
            self.culprits[c.get("comm", "?")] += 1
            self.culprit_us[c.get("comm", "?")] += c.get("ran_us", 0)


def sparkline(values, width=40):
    if not values:
        return Text("")
    ticks = "▁▂▃▄▅▆▇█"
    vals = list(values)[-width:]
    lo, hi = min(vals), max(vals)
    span = (hi - lo) or 1
    return Text("".join(ticks[int((v - lo) / span * (len(ticks) - 1))] for v in vals), style=theme["spark"])


def latency_panel(s):
    if s.done and not s.messages:
        d = s.last_sample or {}
        hint = Text("no messages were received.\n\n", style="bold yellow")
        if d.get("syscall_count", 0) < 20:
            hint.append(f"the target made only {d.get('syscall_count', 0)} syscalls "
                        f"({d.get('syscall_errors', 0)} errors): did the command start?\n"
                        "check the path after --, e.g.\n"
                        "  ../../bazel-bin/market-data/md-unix-consumer\n", style="yellow")
        hint.append("is the producer running (started first, same directory)?\n"
                    "is it a socket variant? shm messages have no syscall to read.", style="yellow")
        return Panel(hint, title="latency", box=box.ROUNDED)
    lats = sorted(e["latency_us"] for e in s.window)
    t = Table.grid(padding=(0, 2))
    t.add_column(style="bold")
    t.add_column(justify="right")
    t.add_row("messages", f"{s.messages:,}")
    t.add_row("p50", fmt_us(pct(lats, 0.50)))
    t.add_row("p99", Text(fmt_us(pct(lats, 0.99)), style="bold red" if pct(lats, 0.99) > 1000 else "bold green"))
    t.add_row("max", fmt_us(lats[-1] if lats else 0))
    hist = list(s.lat_history)
    rng = f": {fmt_us(min(hist))} … {fmt_us(max(hist))}" if hist else ""
    body = Group(t, Text(""), Text("per message, oldest → newest" + rng, style="dim", no_wrap=True,
                                   overflow="ellipsis"),
                 sparkline(hist, width=44))
    return Panel(body, title=f"latency (last {min(len(s.window), WINDOW)} msgs)", box=box.ROUNDED)


def breakdown_panel(s):
    if not s.window:
        msg = "no messages" if s.done else "waiting for messages…"
        return Panel(Text(msg, style="dim"), title="where the time went")
    if "queued_us" not in s.window[-1]:
        return Panel(Text("run µblame with --breakdown or --culprit", style="dim"), title="where the time went")
    n = len(s.window)
    avg = {k: sum(e.get(k + "_us", 0) for e in s.window) / n for k in COLORS}
    total = sum(avg.values()) or 1
    width = 46
    bar = Text()
    for k, color in COLORS.items():
        bar.append("█" * max(0, round(avg[k] / total * width)), style=color)
    rows = Table.grid(padding=(0, 2))
    rows.add_column()
    rows.add_column(justify="right")
    rows.add_column(justify="right")
    labels = {"queued": "queued (consumer busy)", "wait_cpu": "waiting for a CPU", "kernel": "kernel delivery"}
    for k, color in COLORS.items():
        rows.add_row(Text("■ " + labels[k], style=color), fmt_us(avg[k]), f"{avg[k] / total * 100:5.1f} %")
    return Panel(Group(bar, Text(""), rows), title="where the time went (avg per message)", box=box.ROUNDED)


def culprit_panel(s):
    t = Table(box=box.SIMPLE, expand=True)
    t.add_column("who held the CPU")
    t.add_column("msgs", justify="right")
    t.add_column("ran", justify="right")
    for comm, n in s.culprits.most_common(4):
        t.add_row(comm, str(n), fmt_us(s.culprit_us[comm]))
    note = Text("")
    if s.last_sample and "culprit_attributed_pct" in s.last_sample:
        cov = s.last_sample["culprit_attributed_pct"]
        style = "green" if cov >= 50 else "yellow"
        note = Text(f"culprits cover {cov:.0f} % of wait_cpu", style=style)
        if cov < 50:
            note.append("  → mostly not contention (quota throttling?)", style="yellow")
    if not s.culprits:
        msg = "no CPU waits attributed"
        if s.window and "culprit" not in s.window[-1] and "queued_us" not in s.window[-1]:
            msg += " (use --culprit)"
        return Panel(Text(msg, style="dim"), title="culprits")
    return Panel(Group(t, note), title="culprits (A3)", box=box.ROUNDED)


def slowest_panel(s):
    t = Table(box=box.SIMPLE, expand=True)
    for col, j in (("symbol", "left"), ("latency", "right"), ("queued", "right"),
                   ("wait cpu", "right"), ("kernel", "right"), ("culprit", "left")):
        t.add_column(col, justify=j)
    for lat, e in s.slowest:
        c = e.get("culprit") or {}
        t.add_row(e.get("symbol", "?"), fmt_us(lat), fmt_us(e.get("queued_us", 0)),
                  fmt_us(e.get("wait_cpu_us", 0)), fmt_us(e.get("kernel_us", 0)), c.get("comm", ""))
    return Panel(t, title="slowest messages", box=box.ROUNDED)


def syscall_panel(s):
    d = s.last_sample
    if not d:
        return Panel(Text("waiting for the first Sample…", style="dim"), title="syscalls")
    labels = ["<10µs", "<100µs", "<1ms", "<10ms", "≥10ms"]
    hist = d.get("syscall_duration_histogram", [0] * 5)
    top = max(hist) or 1
    t = Table.grid(padding=(0, 1))
    t.add_column(justify="right", style="dim")
    t.add_column()
    t.add_column(justify="right")
    for lab, v in zip(labels, hist):
        t.add_row(lab, Text("▇" * round(v / top * 20), style=theme["bar"]), f"{v:,}")
    head = Text(f"{d.get('syscall_count', 0):,} syscalls, {d.get('syscall_errors', 0)} errors (last Sample)")
    return Panel(Group(head, t), title="syscalls (required output)", box=box.ROUNDED)


def render_finding(e):
    t = Text()
    c = e.get("culprit") or {}
    ev = e.get("evidence") or {}
    t.append("⚠ " + e.get("finding", "finding"), style="bold yellow")
    if "cpu" in e:
        t.append(f" on CPU {e['cpu']}")
    if c:
        t.append(f": {c.get('comm', '?')} (pid {c.get('pid', '?')})", style="bold")
    bits = []
    if "messages_affected" in ev:
        bits.append(f"{ev['messages_affected']}/{ev.get('messages', '?')} msgs affected")
    if "wait_cpu_share_pct" in ev:
        bits.append(f"waiting for CPU = {ev['wait_cpu_share_pct']:.0f} % of latency")
    if "culprit_attributed_pct" in ev:
        bits.append(f"culprit explains {ev['culprit_attributed_pct']:.0f} % of the wait")
    if bits:
        t.append("\n   " + " · ".join(bits), style="dim")
    if e.get("fix"):
        t.append("\n   fix: ", style="bold")
        t.append(e["fix"], style="bold green")
    exp = e.get("expected_p99_us")
    if exp:
        t.append(f"   p99 {fmt_us(exp.get('before', 0))} → {fmt_us(exp.get('after', 0))}", style="green")
        if e.get("confidence"):
            t.append(f" ({e['confidence']})", style="dim")
    return t


def render_ranking(e):
    t = Text()
    t.append("fix ranking", style="bold cyan")
    t.append(f" ({e.get('confidence', '')}), p99 now {fmt_us(e.get('p99_us', 0))}:")
    if not e.get("fixes"):
        t.append("\n   nothing to fix: no culprit held the consumer's CPU. ", style="green")
        t.append("The latency is the consumer's own pace (queueing).", style="dim")
    for i, f in enumerate(e.get("fixes", [])[:4], 1):
        t.append(f"\n   {i}. {f.get('fix', '?')}")
        t.append(f"   p99 → {fmt_us(f.get('p99_after_us', 0))}", style="green")
        t.append(f"  (-{f.get('gain_pct', 0):.0f} %)", style="bold green")
    return t


def events_panel(s):
    if not s.other_events:
        msg = "findings (--diagnose) and the fix ranking (--rank) appear here; --all turns them on"
        return Panel(Text(msg, style="dim"), title="diagnosis & fixes")
    parts = []
    for e in s.other_events:
        ev = e.get("event")
        if ev == "finding":
            parts.append(render_finding(e))
        elif ev == "fix_ranking":
            parts.append(render_ranking(e))
        else:
            parts.append(Text(json.dumps(e)[:200], overflow="ellipsis", no_wrap=True, style="dim"))
    return Panel(Group(*parts), title="diagnosis & fixes (D / B)", box=box.ROUNDED)


KEYS = [("q", "quit"), ("space", "pause"), ("t", "theme"), ("?", "help")]
HELP = Text.from_markup(
    "[bold]µblame TUI[/bold], a read-only view of µblame's JSON lines\n\n"
    "[bold]latency[/bold]  producer timestamp → consumer read, measured in the kernel (A1)\n"
    "[bold]where the time went[/bold]  queued (consumer busy) / waiting for a CPU / kernel (A2)\n"
    "[bold]culprits[/bold]  who ran on the consumer's CPU while it waited (A3); low coverage = not\n"
    "    contention (e.g. its own CPU quota)\n"
    "[bold]diagnosis & fixes[/bold]  findings with the fix command (D), fix ranking by p99 (B)\n"
    "[bold]syscalls[/bold]  the assignment's required histogram\n\n"
    "q quit · space pause/resume · t next theme · ? close this help")


def footer(s):
    t = Text(" ")
    for k, what in KEYS:
        t.append(f" {k} ", style="reverse")
        t.append(f" {what}  ")
    t.append(f"  theme: {theme['name']}", style="dim")
    if s.paused:
        t.append("   ⏸ PAUSED (data still being read)", style="bold yellow")
    return t


def render(s):
    with s.lock:
        status = "target exited · q to quit" if s.done else "live"
        if s.paused:
            status += " · paused"
        header = Text(f" µblame  pid {s.pid or '?'}  ·  {s.messages:,} messages  ·  {s.samples} Samples  ·  "
                      f"{status}  ·  {time.monotonic() - s.start:.0f}s ", style=theme["header"])
        layout = Layout()
        if s.help:
            layout.split_column(Layout(header, size=1), Layout(Panel(HELP, title="help", box=box.ROUNDED)),
                                Layout(footer(s), size=1))
            return layout
        layout.split_column(Layout(header, size=1), Layout(name="top", size=12),
                            Layout(name="mid", size=10), Layout(name="bottom"), Layout(footer(s), size=1))
        layout["top"].split_row(Layout(latency_panel(s), ratio=2), Layout(breakdown_panel(s), ratio=3))
        layout["mid"].split_row(Layout(culprit_panel(s), ratio=2), Layout(syscall_panel(s), ratio=3))
        layout["bottom"].split_column(Layout(slowest_panel(s)), Layout(events_panel(s), size=10))
        return layout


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
                set_theme(s.theme_i)
            elif ch == b"?":
                s.help = not s.help


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("file", nargs="?", help="µblame JSON lines (default: stdin)")
    ap.add_argument("--replay", action="store_true", help="pace a recorded file by its message timestamps")
    ap.add_argument("--speed", type=float, default=0.05, help="replay speed factor (default 0.05 = 20x slower)")
    ap.add_argument("--once", action="store_true", help="read everything, print the final frame, exit")
    args = ap.parse_args()

    stream = open(args.file) if args.file else sys.stdin
    s = State()
    if args.once:
        reader(stream, s, False, 1)
        Console().print(render(s), height=42)
        return
    th = threading.Thread(target=reader, args=(stream, s, args.replay, args.speed), daemon=True)
    th.start()
    quit_ev = threading.Event()
    tty = open_tty()
    if tty:
        threading.Thread(target=keys, args=(tty, s, quit_ev), daemon=True).start()
    try:
        with Live(render(s), refresh_per_second=10, screen=True) as live:
            frame = render(s)
            while not quit_ev.is_set():
                if not s.paused:
                    frame = render(s)
                elif s.help:
                    frame = render(s)
                live.update(frame)
                time.sleep(0.1)
    except KeyboardInterrupt:
        pass
    finally:
        restore_tty(tty)


if __name__ == "__main__":
    main()

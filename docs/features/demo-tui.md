# I: Demo TUI (#37)

## What it does

`tools/tui.py` is a thin, read-only live view over µblame's JSON lines, **for the
demo only**. The product is the CLI; the TUI just renders its stream, so CI and
agents keep using the same JSON. It has no logic beyond aggregating for display.

```console
sudo ublame --tui -- ./md-unix-consumer                         # live, one command
sudo ublame --culprit -- ./md-unix-consumer | tools/tui.py      # the same, as a pipe
tools/tui.py results/scenarios/neighbour-market-data-unix.json --replay   # paced by message timestamps
tools/tui.py FILE --once                                         # print the final frame and exit
```

Panels:

| Panel | From |
| ----- | ---- |
| latency: messages, rolling p50 / p99 / max (last 500 messages), p99 sparkline per Sample | A1 events, Samples |
| where the time went: queued / waiting for a CPU / kernel, as a bar and percentages | A2 |
| culprits: who held the CPU, messages and run time; **coverage** of `wait_cpu` (warns "mostly not contention (quota throttling?)" under 50 %) | A3 (`culprit`, `culprit_attributed_pct`) |
| syscalls: the required histogram of the last Sample | required output |
| slowest messages: top 5 with their breakdown and culprit | A1–A3 |
| diagnosis & fixes: D's findings (⚠ finding, evidence, `fix:` command, expected p99) and B's fix ranking, as text | D, B |

Needs Python 3 and `rich`, no root.

## How it was checked

`--once` on the scenario results (`scenarios/run.sh`, #14):

- **neighbour**: 87 % of the latency is "waiting for a CPU", culprit `stress-ng-cpu`
  on 100 of 100 messages, coverage 100 %.
- **quota (1 %)**: 99 % "waiting for a CPU", but the named tasks (`claude`,
  a browser worker) cover only ~12–24 % of the wait, and the TUI says so:
  "mostly not contention (quota throttling?)".

## Example (neighbour scenario, final frame)

```text
 µblame  pid 1299878  ·  1 Samples  ·  done  ·  0s                                                                                
╭──────────── latency (last 100 msgs) ─────────────╮╭────────────────── where the time went (avg per message) ───────────────────╮
│ messages      100                                ││ ██████████████████████████████████████████████                             │
│ p50       4.80 ms                                ││                                                                            │
│ p99       5.17 ms                                ││ ■ queued (consumer busy)  806.9 µs   16.7 %                                │
│ max       5.17 ms                                ││ ■ waiting for a CPU        4.01 ms   83.1 %                                │
│                                                  ││ ■ kernel delivery           6.8 µs    0.1 %                                │
│ p99 per Sample                                   ││                                                                            │
│ ▁                                                ││                                                                            │
│                                                  ││                                                                            │
│                                                  ││                                                                            │
│                                                  ││                                                                            │
╰──────────────────────────────────────────────────╯╰────────────────────────────────────────────────────────────────────────────╯
╭───────────────── culprits (A3) ──────────────────╮╭──────────────────────── syscalls (required output) ────────────────────────╮
│                                                  ││ 180 syscalls, 6 errors (last Sample)                                       │
│   who held the CPU          msgs           ran   ││  <10µs ▇▇▇▇▇▇▇▇▇▇▇▇▇▇▇▇▇▇▇▇ 150                                            │
│  ──────────────────────────────────────────────  ││ <100µs ▇▇▇                   26                                            │
│   stress-ng-cpu              100     309.34 ms   ││   <1ms                        3                                            │
│                                                  ││  <10ms                        1                                            │
│ culprits cover 100 % of wait_cpu                 ││  ≥10ms                        0                                            │
│                                                  ││                                                                            │
│                                                  ││                                                                            │
╰──────────────────────────────────────────────────╯╰────────────────────────────────────────────────────────────────────────────╯
╭─────────────────────────────────────────────────────── slowest messages ───────────────────────────────────────────────────────╮
│                                                                                                                                │
│   symbol                     latency             queued             wait cpu           kernel   culprit                        │
│  ────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────  │
│   GOOGL                      5.17 ms            1.54 ms              3.63 ms           3.3 µs   stress-ng-cpu                  │
│   F                          5.17 ms            1.54 ms              3.62 ms           3.8 µs   stress-ng-cpu                  │
│   NVDA                       5.17 ms            1.53 ms              3.64 ms           4.3 µs   stress-ng-cpu                  │
```

## Keys and themes

Borrowed from `adbtop` (a ratatui TUI for Android), adapted to a read-only view:
a key-hint bar at the bottom, and keys read from `/dev/tty` (stdin is the JSON stream).

| Key | Action |
| --- | ------ |
| `q` | quit |
| `space` | pause the display (data keeps being read; resume shows the current state) |
| `t` | next theme: default, gruvbox, nord, mono (for projectors) |
| `?` | help: what each panel means |

The latency panel shows a sparkline of the **latency of each message, oldest → newest**
(last 44 messages), so a short run still shows its shape: in the neighbour scenario it
jumps from ~3 ms to ~7 ms when stress-ng takes the core for its time slice.
Checked in a pseudo-terminal: `t`, `space`, `?` and `q` take effect; `q` leaves no process.

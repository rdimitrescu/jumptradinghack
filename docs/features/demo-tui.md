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

**How to start it (DI14, #62):** `./quickstart.sh` from a fresh clone (checks and installs
the prerequisites, builds, opens the TUI on io-intensive/unix), or `./run.sh <workload> <ipc>
--tui` (any role and mode). `run.sh --tui` runs `observer --all ... | tools/tui.py` with the
TUI as you, not under sudo: sudo's `PATH` and `HOME` would hide a `pip --user` or `.venv` copy
of rich (`tools/requirements.txt`). `q` quits; Ctrl-C also restores the terminal.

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

## Look (v2, instrument style)

Redesigned after instrument-style terminal tools (dense panels, braille line charts
with a time axis, heatmaps, tables with inline bars, page tabs, a key bar), with
µblame's own data. Overview page, read top-left to bottom-right: how bad → why →
who → what to do.

| Panel | Shows |
| ----- | ----- |
| Message latency | braille line of each message's latency over time (max per time slice), y axis, and a **cause strip** under it: the part that dominated at each moment (amber queued, red waiting for a CPU, blue kernel) |
| Now | p50 / p99 / p99.9 / max; **WHY**: share of queued / waiting for a CPU / kernel with bars, avg per message and a one-line verdict ("the consumer is too slow for the feed", "another task is taking the consumer's CPU"); the required syscall histogram; BPF cost per message |
| How latency is distributed | one bar per latency range (1-2-5 steps) with % of messages and the ranges holding p50 and p99 marked |
| Culprits | who held the consumer's core, messages, run time, share bar, coverage gauge (warns under 50 %: quota throttling?) |
| Diagnosis & fixes | bottom left, most of the row (4:1): D's findings with the `$ fix` command and expected p99, B's fix ranking ("not worth it" under 5 %); the Agent loop panel takes its place during `agent_loop.py --tui` |
| Slowest messages | bottom right, narrow (at least 34 columns): symbol, latency, MOSTLY ("79% wait cpu"); page 2 has the full view: a stacked bar with its legend in the header, the three parts in µs, culprit |

Pages: `1` Overview, `2` Messages (40 slowest), `3` Help. Keys: `space` pause, `t` theme
(amber, nord, mono for projectors), `q` quit. `--once --page N --theme NAME` prints one frame.

![neighbour scenario](img/tui-neighbour.png)

![io-intensive baseline](img/tui-io.png)

## Findings in the TUI (DI13, #61)

The TUI shows D's JSON and adds no diagnosis of its own (`docs/PLAN.md`).

- **Verdict line (Now).** Once D's findings arrive, the verdict is the top finding,
  prefixed `µblame` (`▲ sh ×2 takes its CPU 7`, `▲ throttled by its own CPU quota`,
  `▲ slow consumer: fsync on the message path`). After a `--diagnose` run with no
  finding it reads `µblame no findings: nothing to fix`. Before that, the split-based
  guess is still shown but is labelled `live`.
- **Findings are end-of-run.** While the run is going, the Diagnosis panel says
  "findings at the end of the run (-d or target exit)". Ctrl-C ends the TUI along with
  the observer, so the demo always uses `-d` or launch mode.
- **Diagnosis panel.** Each new key is shown when it is present and skipped when it is
  absent, so today's findings render as before:

| Key | Shown as |
| --- | -------- |
| `impact.grade`, `impact.gain_pct` (#53) | badge `HIGH −58% p99` after the finding name. Findings keep D's order. When findings carry `impact`, the fix ranking is hidden (it repeats the gains) and the panel gets more width. |
| `culprit.pids` (#49) | `sh (pids 5121, 5122)`, plus one `$ taskset …` line per command in the `; `-joined fix |
| `evidence.explained_pct`, `evidence.breakdown_p99_us` (#52) | `explains 58% of p99` after the p99 line; `p99 msgs queued … · wait cpu … · kernel …` |
| `evidence.sched`, `evidence.observer` (#56, #58) | one dim line: `sched involuntary 40 migrations 0 · µblame 0.8µs/msg (0.02% of latency)` |
| `slow_consumer`: `syscall`, `queued_share_pct` (#55) | `syscall fsync 1 per message · 2,069 slow calls`. Its fix is printed as `advice …`, never behind a `$` prompt: only `cpu_contention` and `cpu_quota_throttling` fixes are commands. |
| two findings, `evidence.wait_share_pct` (#57) | compact form: each finding shows its badge, `62% of the wait`, the fix and (if estimated) p99 before → after |

These were checked with hand-written JSON lines (the D keys from #52, #53, #55-#58
are not all on `main` yet) piped into `tools/tui.py --once`; the recorded runs in
`results/scenarios/` render the same Diagnosis panel as before, and only the verdict
line changes (`live →` / `µblame ▲`).

## The agent loop in the TUI (`tools/agent_loop.py --tui`)

Both µblame runs stream into the TUI live (`--all`, the same features `--tui` turns on).
Between the two runs a frame shows the agent's proposal and the allowlist decision. The
loop prints these as an `{"event":"agent_proposal","agent","finding","fix","allowed","decision"}`
line, which only the TUI reads. The last frame is the rerun, with the **Agent loop** panel in
place of Diagnosis. It reads from the `fix_verdict` line: the fix (one `taskset … <pid>` line with the
pids when the fix has one command per pid), `allowlist ✓`, pids `also_moved` outside the
estimate, the verdict (`FIXED`, `NOT FIXED`, or whatever verdict the line carries) with the gain,
`findings_left`, and p99 before / predicted / measured as bars. Each frame stays until `q`.
Without a terminal each frame is printed once. Because the panel only needs `fix_verdict`, a
recorded transcript replays it: `tools/tui.py verdict.jsonl --once`.

Real run (CPU 7, two busy loops, concurrent with other workers' runs), final frame:

```text
┌─  Agent loop · the agent acts, µblame judges  ──────────────────────────────┐
│ AGENT scripted proposes, for ▲ cpu_contention                               │
│   $ taskset -a -cp 0-6,8-19 653226                                          │
│   allowlist ✓ on the allowlist, applied  (+ 653227, not estimated)          │
│    FIXED   p99 −97%   no findings left                                      │
│   p99 before    3.55ms  ████████████████████████████                        │
│   predicted    191.0µs  ██                                                  │
│   measured     110.9µs  █                                                   │
└─────────────────────────────────────────────────────────────────────────────┘
```

The agent is the scripted one until `--agent` (#60) lands; the panel then shows the
`agent` key if the lines carry it.

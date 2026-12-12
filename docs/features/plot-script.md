# H: Plot script

## What it does

`tools/plot.py` turns the observer's JSON-lines output into PNGs for `REPORT.md`
and the slides. Each `*.json` file is one run; it writes one set of PNGs per run:

| PNG | What it plots | When |
| --- | ------------- | ---- |
| `syscall_hist.png` | `syscall_duration_histogram` summed over all Samples (`<10µs`, `<100µs`, `<1ms`, `<10ms`, `≥10ms`) | always |
| `syscalls_per_sec.png` | `syscall_count` of each Sample, per second since the first Sample | always |
| `latency_hist.png` | A1 message latency, log2 µs buckets, with p50 / p99 / max | when the run has A1 data |
| `latency_breakdown.png` | A2 average `queued` / `wait_cpu` / `kernel` per message, and every message stacked in arrival order | when the run has A2 data |

A line with an `"event"` key is an event; every other line is an interval Sample.
For latency it uses only `{"event":"message",...}` lines and ignores other event
types. The latency histogram is the sum of the Samples' `message_latency_hist`,
or, if those are missing, the events' `latency_us` binned the same way. The
breakdown averages the events' `queued_us` / `wait_cpu_us` / `kernel_us`, or
falls back to the Samples' `breakdown_avg_us` weighted by `messages`.
Unparseable lines (for example, a truncated last line from a killed observer)
are skipped with a warning, and empty files are reported and skipped.

## Usage

No root needed. It needs Python 3 and matplotlib. If matplotlib is not
installed, use a venv in the worktree (`.venv/` is git-ignored):

```sh
python3 -m venv .venv && .venv/bin/pip install matplotlib
.venv/bin/python tools/plot.py                         # results/ and results-alex/ -> plots/
.venv/bin/python tools/plot.py results-alex -o /tmp/p  # any directories or single files
```

Output goes to `<out>/<input directory name>/<run>/*.png` (default `plots/`, git-ignored).
The output is keyed by the input directory because `results/` and `results-alex/`
hold the same file names.

## How it was checked

- **Acceptance:** `tools/plot.py -o <scratch>` on `results/` and `results-alex/`
  (36 files) exits 0 with no warnings (`-W error::UserWarning`):
  `36 runs, 30 plotted, 6 empty`. All 18 runs in `results/` get a set, and so
  do the 12 non-empty runs in `results-alex/`. The six market-data files in
  `results-alex/` are empty (0 bytes) and are skipped. Total: 60 PNGs (2 per run, since
  neither directory has A1/A2 data).
- **Edge cases in the real data:** single-Sample runs (all of market-data) are drawn
  with markers, so they still show a point. All-zero runs (cpu-intensive/shm) use
  linear axes, so they do not hit log-of-zero.
- **A1/A2 plots: checked on real captures.** A1/A2 are opt-in since #47 (see
  [cli.md](cli.md)), so I ran the observer with `--breakdown` in launch mode,
  with the producer started first (like `run.sh`):
  `sudo -n observer --breakdown -- md-unix-consumer > run.json`, then
  `tools/plot.py run.json`. This was on a VMware VM (20 vCPUs, kernel
  7.0.0-1007-vmware), with two runs:

  | Run | Messages | Latency p50 / max | Average breakdown |
  | --- | -------- | ----------------- | ----------------- |
  | market-data/unix consumer | 100 | 35.4 µs / 58.1 µs | queued 33.4 µs (98%), kernel 0.6 µs, wait_cpu 0.0 µs |
  | io-intensive/net consumer | 9,998 | 10.5 s / 20.4 s | queued 10.4 s (≈100%), wait_cpu 140 µs, kernel 3.7 µs |

  - In both runs, `queued + wait_cpu + kernel == latency` for every message
    (0 mismatches). The p50, p99 and max in the plot titles match the Sample's
    `message_latency_us`, and the histogram's bars add up to the message count.
  - Fixed after the first real run:
    - Long latencies now print in ms or s instead of `20,438,389.1 µs` and a `1e7`
      axis offset.
    - The per-message panel says how many messages carry
      `wait_cpu_lower_bound` (9,974 of 9,998 in io-intensive). For those messages,
      `wait_cpu` is only a lower bound.
  - Earlier, a synthetic fixture also tested the fallbacks: events without a
    histogram, Samples with only `breakdown_avg_us`, unknown event types, and a
    truncated last line.

## Example output (real data)

io-intensive/unix consumer: the `<10ms` bucket (8,638 of 30,043 syscalls) is the
`fsync` after every message. The disk dominates, not the IPC.

![io-intensive unix consumer syscall histogram](img/plot-io-unix-consumer-syscall-hist.png)

cpu-intensive consumer, same 10,000 values. The net variant does about 1,100
syscalls/s for the whole run (one `recv` per value, 9,990 in total).

![cpu-intensive net consumer syscalls per second](img/plot-cpu-net-consumer-syscalls-per-sec.png)

The unix variant does 15 syscalls in total (batched `readv`). It is flat at 0
for most of the run, while the consumer computes.

![cpu-intensive unix consumer syscalls per second](img/plot-cpu-unix-consumer-syscalls-per-sec.png)

market-data/unix consumer with `--breakdown`: latency grows from 6 µs to 58 µs
over 100 messages and is almost all `queued`. The producer gets ahead and each
packet waits in the socket while the consumer handles earlier ones. The consumer
never waits for a CPU (`wait_cpu` ≈ 0), and the kernel path costs under 1 µs.

![market-data unix consumer latency breakdown](img/plot-md-unix-consumer-latency-breakdown.png)

## What it shows

- The syscall histogram shows *how long* syscalls take, which is where the
  io-intensive `fsync` cost shows up.
- Syscalls per second shows *how the program talks to the kernel over time*:
  batching (unix: 15 syscalls) versus one call per value (net: 9,990), for the
  same work.
- Neither shows anything for a process that does not make syscalls
  (cpu-intensive/shm consumer: 0 syscalls for 67 of its 68 Samples at 100% CPU,
  and 8 in the last one, at exit). This is why the
  per-message latency plots (A1/A2) exist: they show queueing and CPU wait that
  a syscall histogram cannot see.
- The latency breakdown shows *where* each message's latency went. In both real
  runs it is queueing in the socket, not CPU wait or the kernel path. The fix is on
  the consumer side (process faster or batch reads), not in scheduling or the network
  stack.

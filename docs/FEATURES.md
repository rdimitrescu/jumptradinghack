# Feature catalogue

The source for feature issues: one row becomes one issue, created by hand with
the **Observer feature** template (`.github/ISSUE_TEMPLATE/feature.md`). Put
the Feature ID in the issue title, e.g. `[F01] Per-syscall breakdown`.

Size: **S** < 1 h, **M** 1-2 h, **L** > 2 h. Priority: **P1** first.

## Product

Everything ships as **one `observer` binary**. Every feature adds to the same
**Sample** line (required keys first and unchanged, extra keys appended) or
emits its own event lines with an `"event"` key. F00 makes each feature a
separate module, so features can be built one per agent without touching each
other's files.

## Foundation

| ID | Feature | Pri | Size | Depends on |
| -- | ------- | --- | ---- | ---------- |
| F00 | Feature module layout: `observer/features/<name>.{bpf.c,c}`, a module table in `main.c`; required syscall stats become the first module with byte-identical output | P1 | M | none |
| F99 | Launch mode `observer -- <cmd>` + re-collect market-data (colleague) | P1 | M | none |

## Syscalls

| ID | Feature | Pri | Size | Depends on |
| -- | ------- | --- | ---- | ---------- |
| F01 | Per-syscall breakdown: count, errors, histogram per syscall name | P1 | S | F00 |
| F02 | Top-N slowest syscalls per Interval (syscall, duration, thread) | P2 | M | F00, F20 |
| F03 | Tail-latency percentiles: log2 histograms with p50/p99/p99.9 | P1 | S | F00 |
| F04 | Latency alerts: threshold exceeded -> log syscall, duration, runnable delay during it | P3 | M | F08, F20 |
| F05 | User stack traces for slow syscalls (`bpf_get_stack()`) | P3 | L | F20 |

## Scheduler

| ID | Feature | Pri | Size | Depends on |
| -- | ------- | --- | ---- | ---------- |
| F06 | CPU time and `cpu_percent` (`sched_switch`) | P1 | S | F00 |
| F07 | Context switches and CPU migrations | P1 | S | F00 |
| F08 | Runnable delay + histogram (`sched_wakeup`, `sched_wakeup_new`, `sched_switch`) | P1 | M | F00 |
| F09 | Off-CPU time split runnable vs. blocked + histogram | P1 | M | F00 |
| F10 | Wake-up chain: who wakes the Target, and producer-wakeup to consumer-run latency per IPC Variant | P1 | M | F00 |
| F11 | IRQ/softirq interference on the Target's CPU | P3 | M | F00 |

## Memory and I/O

| ID | Feature | Pri | Size | Depends on |
| -- | ------- | --- | ---- | ---------- |
| F12 | Page faults (minor/major) and RSS, without `/proc` | P2 | M | F00 |
| F13 | I/O per resource: bytes/ops per file, socket, pipe | P2 | M | F00 |
| F14 | Block I/O latency, attributed to the Target where possible | P3 | M | F00 |
| F15 | Socket receive-queue depth (how far behind the feed the consumer is) | P2 | M | F00 |
| F16 | Futex contention: wait time per lock address | P2 | M | F00 |

## Observer

| ID | Feature | Pri | Size | Depends on |
| -- | ------- | --- | ---- | ---------- |
| F17 | CLI options: interval, output file, duration (coordinate with F99) | P2 | S | F00, F99 |
| F18 | Several processes / whole process tree, per-PID lines | P2 | M | F00 |
| F19 | Thread lifecycle events (`thread_start`, `thread_exit`) | P2 | S | F00 |
| F20 | Ring buffer event stream (`BPF_MAP_TYPE_RINGBUF`) | P2 | M | F00 |
| F21 | Logging levels (`-v`, `-q`) and separate diagnostics log | P3 | S | F00 |
| F22 | Observer overhead: with/without timings + BPF program run time | P1 | S | F00 |

## Application metrics

| ID | Feature | Pri | Size | Depends on |
| -- | ------- | --- | ---- | ---------- |
| F23 | uprobes on workload functions (e.g. `map_set`) for messages/s, no workload changes | P3 | M | F00 |

## Analysis and tooling

| ID | Feature | Pri | Size | Depends on |
| -- | ------- | --- | ---- | ---------- |
| F24 | Plot script: PNGs from `results/*.json` | P1 | S | none |
| F25 | Live terminal dashboard for the demo | P3 | M | F00 |
| F26 | New scenarios: `stress-ng` load, bursts, slow consumer, `taskset` pinning | P2 | M | none |
| F27 | Comparison with `strace -c`, `perf trace`, `bpftrace` (accuracy, overhead) | P2 | S | none |

## Code quality

| ID | Feature | Pri | Size | Depends on |
| -- | ------- | --- | ---- | ---------- |
| F28 | CI: GitHub Action that builds everything | P2 | S | none |
| F29 | Unit tests for user-side helpers (deferred: tests skipped for now) | P3 | S | F00 |
| F30 | Scripts use `sudo -n` so they work with the sudoers rule | P1 | S | none |

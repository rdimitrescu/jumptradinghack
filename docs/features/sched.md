# I05/I06: CPU time, context switches and CPU migrations (#21, #22)

## What it does

With `--sched` (also part of `--all`), every Sample gets the scheduler view of
the Target, aggregated over all its threads. The keys are appended after the
required keys (and after the other features' keys):

| Key | Meaning |
| --- | ------- |
| `cpu_time_ms` | Time the Target's threads were actually on a CPU, **cumulative** since the observer attached (README section 1). |
| `cpu_percent` | `delta cpu_time / delta wall time × 100` for this Interval. Can exceed 100 with several threads. |
| `context_switches` | Times a Target thread was switched out in this Interval (README section 3). |
| `voluntary_switches` | ... of which it blocked (`prev_state != TASK_RUNNING` and not preempted): `recvfrom`, `fsync`, `futex`, sleep. |
| `involuntary_switches` | ... of which it was preempted while still runnable. Same split as the kernel's `nvcsw` / `nivcsw`. |
| `cpu_migrations` | `sched_migrate_task` events for Target threads in this Interval (README section 7). |

Without `--sched` the skeleton is not opened and the Sample is byte-identical to
the required one.

## How it works

`observer/sched.bpf.c` (own skeleton, `target_tgid` rodata like the other modules):

- `tp_btf/sched_switch`: when a Target thread is switched **in**, its timestamp
  goes to a hash `oncpu[tid]`. When it is switched **out**, the slice is added to
  a per-CPU `cpu_ns` and the switch is counted as voluntary or involuntary
  (`preempt` flag and `prev_state`).
- `tp_btf/sched_migrate_task`: counts migrations of Target threads (the same
  kernel point, `set_task_cpu()`, that perf's `cpu-migrations` counts).

`observer/sched.c` sums the per-CPU counters and, at sample time, adds the slices
still open in `oncpu` (`now - switch_in` for each thread on a CPU right now). So a
busy-polling thread that never switches out still shows its full CPU time in
every Interval instead of one lump when it is finally preempted. Both sides use
`CLOCK_MONOTONIC` (`bpf_ktime_get_ns()`). No `/proc`.

Limitation: in attach mode (`-p PID`), a thread that is on a CPU when the
observer attaches is only counted from its next switch-in. In launch mode the
Target is stopped until the programs are attached, so nothing is missed.

## How it was measured

Bare metal, 16 CPUs, kernel 7.0.0-44-generic, observer via `sudo -n`, workloads
started from their variant directory, producer first, consumer launched by the
observer (`--sched -- <consumer>`). Noisy neighbour with
`FLAGS="--sched --culprit" scenarios/run.sh neighbour` (consumer and
`stress-ng --cpu 2` pinned to CPU 15).

| Workload (consumer) | syscalls / s | cpu_percent | switches / s | voluntary | involuntary | migrations / s |
| ------------------- | -----------: | ----------: | -----------: | --------: | ----------: | -------------: |
| cpu-intensive / shm (busy-poll) | 0 | 100.0 | 2-12 | 0 | 2-12 | 0-2 |
| io-intensive / unix | ~8,300 | 12.5-13.8 | ~4,150 | ~4,140 | 3-20 | 22-110 |
| io-intensive / unix, neighbour | ~3,950 | 4.7-5.4 | ~1,980 | ~1,980 | 0-1 | 0-1 (pinned) |
| market-data / unix (whole run, 100 msgs) | 139 | n/a (2.2 ms) | 2 | 2 | 0 | 0 |
| market-data / unix, neighbour | 180 | n/a (3.2 ms) | 4 | 2 | 2 | 1 |

Example Sample (cpu-intensive/shm consumer, `--sched -d 4s`):

```json
{"timestamp":1797078607,"pid":1810429,"syscall_count":0,"syscall_errors":0,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[0,0,0,0,0],"cpu_time_ms":2002.0,"cpu_percent":100.0,"context_switches":2,"voluntary_switches":0,"involuntary_switches":2,"cpu_migrations":0}
```

## What it shows

- **Busy-poll vs blocking.** The shm consumer burns a full core (100.0 %) with
  zero syscalls, and every switch it has is involuntary (the scheduler takes the
  CPU away). The socket consumer uses ~13 % of a core and switches out about
  once per message (~4,150 voluntary switches/s for ~8,300 syscalls/s): it sleeps
  in `recvfrom` and `fsync` between messages.
- **Noisy neighbour.** With `stress-ng` on its core, the market-data consumer
  gets preempted (2 involuntary switches where the baseline has 0) and A3 names
  `stress-ng-cpu` as the culprit for all 100 messages. The io-intensive consumer
  instead shows the neighbour as lost throughput: half the messages per second,
  CPU share down from ~13 % to ~5 %, still almost no involuntary switches,
  because a thread that blocks before its slice ends is not preempted; its cost
  is waiting for the CPU after each wakeup (A2's `wait_cpu`).
- Pinning (`taskset`) removes migrations (22-110/s unpinned → 0-1/s).

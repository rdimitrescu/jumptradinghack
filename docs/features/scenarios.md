# F: Interference scenarios (cgroups and stress-ng, #14)

## What it does

`scenarios/run.sh` runs the same producer/consumer pair under one kind of
interference at a time and records it with µblame (`--culprit`, which implies
the latency breakdown). Workloads are unchanged: the consumer is only wrapped
when the observer launches it, so it is still observed from its first syscall.

```console
scenarios/run.sh baseline                     # market-data/unix, no interference
scenarios/run.sh neighbour                    # stress-ng --cpu 2 on the consumer's core
scenarios/run.sh quota                        # consumer in a cgroup with CPUQuota=1%
scenarios/run.sh memory                       # io-intensive/unix, MemoryMax=6M, no swap
scenarios/run.sh neighbour io-intensive net   # any socket workload/IPC
CPU=3 QUOTA=5% MEMORY=16M FLAGS=--breakdown scenarios/run.sh quota
```

Output: `results/scenarios/<scenario>-<workload>-<ipc>.json` (µblame JSON lines) and a
one-line summary from `scenarios/summary.py`.

| Scenario | How | Expected trace |
| -------- | --- | -------------- |
| `baseline` | nothing | latency mostly `queued` |
| `neighbour` | `taskset -c CPU consumer` + `stress-ng --cpu 2 --taskset CPU` | `wait_cpu` up; the CPU was busy with a named task (A3: `stress-ng-cpu`) |
| `quota` | `systemd-run --user --scope -p CPUQuota=1%` | `wait_cpu` up by orders of magnitude, in steps of the 100 ms quota period, while the CPU is free |
| `memory` | `systemd-run --user --scope -p MemoryMax=6M -p MemorySwapMax=0` | only if the working set exceeds the limit |

cgroups are set as the user (`systemd-run --user` delegates `cpu` and `memory`),
so the hackathon sudoers rule (observer and strace only) is enough. No VMs: eBPF on
the host cannot see inside a guest.

## How it was measured

Bare metal, Ryzen 7 7735HS (16 CPUs), kernel 7.0.0-44-generic, stress-ng 0.20.01,
µblame `--culprit`; the first tables were taken before A3 landed (breakdown only).

| Scenario (market-data/unix, 100 msgs) | p50 | p99 | avg queued | avg wait_cpu | avg kernel |
| --- | ---: | ---: | ---: | ---: | ---: |
| baseline | 247 µs | 461 µs | 243 µs | **0.1 µs** | 4.7 µs |
| neighbour (stress-ng ×2 on CPU 15) | 3,747 µs | 3,927 µs | 763 µs | **2,949 µs** | 6.0 µs |
| quota (CPUQuota=1%) | 198,349 µs | 297,939 µs | 1,113 µs | **181,386 µs** | 7.8 µs |

| Scenario (io-intensive/unix, 10,000 msgs) | p50 | p99 | avg queued | avg wait_cpu | avg kernel |
| --- | ---: | ---: | ---: | ---: | ---: |
| baseline | 93,986 µs | 154,597 µs | 93,573 µs | 469 µs | 6.4 µs |
| memory (MemoryMax=6M) | 93,428 µs | 150,512 µs | 92,864 µs | 423 µs | 6.3 µs |

## What it shows

- **Each kind of interference moves a different part of the breakdown.** A noisy
  neighbour and a CPU quota both show up as `wait_cpu` (the kernel part does not
  move), but at very different scales: milliseconds of time-slicing against a busy
  task vs. hundreds of milliseconds of throttling. The p50 of the quota run (≈198 ms)
  is about two quota periods, the signature of CFS bandwidth throttling.
- **No false blame.** The memory limit does not bite this workload (the consumer's
  RSS and the ~400 KB of `updates.log` page cache fit in 6 MB), and µblame shows no
  change: p50 and breakdown are within noise of the baseline. Page-fault metrics
  (idea I10) are not built, so memory pressure would only appear indirectly
  (slower syscalls, `queued`).
- **With A3 (`--culprit`), the two `wait_cpu` causes separate, but not by the name.**
  Re-run after A3 landed (p50 6.6 ms neighbour, 99 ms quota this time):

  | | top culprit (messages) | culprit `ran_us` / `wait_cpu_us` (median) |
  | --- | --- | ---: |
  | neighbour | `stress-ng-cpu` (100 of 100) | **0.52** (two stress-ng workers share the core) |
  | quota 1% | `claude` (76), `DedicatedWorker` (23) | **0.13** |

  The neighbour run names the right task. In the quota run the "culprits" are
  whatever happened to run on that core while the consumer was **throttled by its
  own quota**: the CPU was mostly free, and the named tasks covered only ~13 % of
  the wait. So a culprit name alone can mislead; the coverage tells the causes
  apart. Rule for D (#12): if the culprits cover well under half of `wait_cpu`,
  report "CPU quota throttling (cgroup)", not "contention with <task>".

## Notes

- With a wrapper, the observed process starts as `taskset` / `env` + `systemd-run`
  and `exec`s the consumer under the same PID, so their few syscalls are included
  (139 → 180 / 475 syscalls). Message metrics are unaffected.
- stress-ng warns that this machine uses the HPET clocksource (TSC was marked
  unstable at boot); latencies are still consistent run to run.
- `scenarios/run.sh` kills the producer and stress-ng on exit; shm is not offered
  because A1 has no syscall to read its messages from.

## Recordings with findings (D) for replay

Two runs with `--all`, kept for the demo and `tools/tui.py --replay`:

| File | Setup | Finding |
| ---- | ----- | ------- |
| `results/scenarios/diagnose-neighbour-market-data-unix.json` | stress-ng ×2 on CPU 15, consumer pinned there, in a 10 % quota scope (quota not hit) | `cpu_contention`: stress-ng-cpu, wait cpu 65 % of latency, culprit explains 100 %, `$ taskset -a -cp 0-14 <pid>`, p99 2.17 ms → 1.28 ms |
| `results/scenarios/diagnose-quota-market-data-unix.json` | consumer in a `CPUQuota=1%` scope | `cpu_quota_throttling`: quota 1 ms / 100 ms, wait cpu 99 %, culprits explain 0.7 %, `$ echo 'max 100000' > …/cpu.max` |

Gap found: with **both** a 1 % quota and stress-ng on the same core, culprits cover ~52 %
of the wait and D reports **no finding** (between the contention and quota rules). Reported on #12.

# A3: Culprit: who held the consumer's CPU

## What it does

A2 says how long a message waited for the consumer to get a CPU (`wait_cpu_us`).
A3 says **who had that CPU**: the task that ran on the consumer's CPU between the
consumer's wakeup (or preemption) and its switch-in. Each message event gains:

```json
{"event":"message","symbol":"AMZN","latency_us":347.698,"queued_us":0.000,
 "wait_cpu_us":331.959,"kernel_us":15.739,
 "culprit":{"comm":"md-unix-produce","pid":3497,"tid":3497,"cpu":1,"ran_us":331.959},
 "culprits_ran_us":331.959}
```

| Key | Meaning |
| --- | ------- |
| `culprit` | The task that ran longest on the consumer's CPU during this message's `wait_cpu`: its `comm`, `pid` (tgid), `tid`, the `cpu` and its run time `ran_us`. Absent when nothing else ran (`wait_cpu` 0, or the CPU was idle). |
| `culprits_ran_us` | Run time of **all** tasks seen on that CPU during the wait (several culprits can share one wait). Never more than `wait_cpu_us`. |

Each Sample gets the per-Interval summary, appended after A1/A2's keys:

```json
"top_culprits":[{"comm":"md-unix-produce","pid":3497,"tid":3497,"ran_us":24193.526,"messages":100}],
"culprit_attributed_pct":100.0
```

- `top_culprits`: the 3 tasks with the most `culprit` time in the Interval,
  with the number of messages each one was the culprit of.
- `culprit_attributed_pct`: `sum(culprits_ran_us) / sum(wait_cpu_us)`: how much
  of the waiting the observer could put a name on.

Turned on with **`--culprit`** (implies `--breakdown` and `--latency`, see the P
CLI, #47), e.g. `observer --culprit -- ./md-unix-consumer`. Single enable point:
`blame_cfg.culprit` (`observer/blame_api.h`), which also sets the BPF
`culprit_enabled` flag: off, the BPF side records no run segments and no culprit
key is printed. With no flags the output is unchanged.

## How it works

All in `observer/blame.bpf.c`, inside the `sched_switch` program A2 already has:

1. **Run segments per CPU.** On every `sched_switch`, the CPU closes the segment
   of `prev` (`[switched in, now]`, pid, tid, comm) into a per-CPU ring of the last
   32 segments (`cpu_segs`, a `PERCPU_ARRAY`, so each CPU only touches its own).
   The idle task is not recorded.
2. **Attribution at switch-in.** When `next` is a consumer thread that was
   runnable since `since`, the program walks this CPU's ring (`bpf_loop`), clips
   each segment to `[since, now]` and sums the time per tid (up to 4 distinct tasks
   kept per wait). The biggest one and the total are stored with that runnable
   interval in A2's `runq_hist`.
3. **Per message.** A2 already finds the runnable intervals inside `[ts, now]`;
   for each one, the interval's culprit time is scaled by the part of the interval
   inside the window and merged by tid. The biggest is the message's `culprit`.

Both the "CPU" and the "wait" are the consumer's own: the CPU it was finally
switched in on, and the time it was runnable. That is why the culprit can be
any task, including the producer when both share a CPU.

`add_culprit` is a global (non-inlined) BPF function: inlined, its branches in
the `readv` loop pushed `blame_sys_exit` over the verifier limit (`E2BIG`,
seen on the CI kernel).

## Limits

- **Several culprits per wait:** only the biggest is named in the event;
  `culprits_ran_us` counts all of them. Up to 4 distinct tasks are tracked per
  wait; beyond that the smallest drop out (the total still comes from the
  interval sums).
- **32 segments per CPU:** a wait with more than 32 context switches on that CPU
  only sees the last 32, so `culprits_ran_us` is then a lower bound.
- **Migration:** if the consumer is woken on one CPU and pulled to another, the
  tasks on the CPU it ran on are named, not those of the CPU it was queued on first.
- **IRQ/softirq** time on the CPU is not separated: it is counted in the run time
  of the task it interrupted.
- Same coverage as A1/A2: socket variants only.

## How it was measured

1. **CI (GitHub runner, root, the smoke test of a branch build where A1-A3
   were still on by default, `observer -- md-unix-consumer`;
   run 48965614803, same `blame.bpf.c` as pushed).**
   The program loads and passes the verifier on the runner's kernel; 100 messages,
   every one with a `culprit`. On the small runner the producer shares the
   consumer's CPU, and the observer names it for 100 % of `wait_cpu`
   (example above).
2. **Noisy neighbour (acceptance).** A busy loop pinned to the consumer's CPU:

   ```bash
   cd market-data/unix-sock
   taskset -c 3 sh -c 'while :; do :; done' &      # the noisy neighbour
   bazel-bin/market-data/md-unix-producer &
   sudo -n bazel-bin/observer/observer --culprit -- taskset -c 3 bazel-bin/market-data/md-unix-consumer
   ```

   Expected: the culprit is `sh` (the busy loop's pid), with most of `wait_cpu`
   attributed. `stress-ng` is not installed on the dev machine, so the busy loop
   stands in for `stress-ng --cpu 1`.

   Result: see "Acceptance result" below.

## Acceptance result

Dev machine (20 CPUs, kernel 7.0.0-1007-vmware), `sudo -n`, market-data/unix,
consumer pinned to CPU 3, 100 messages:

| | clean | busy loop (`sh`, pid 346290) on CPU 3 |
| --- | --- | --- |
| latency p50 | 30 µs | ~940 µs |
| avg `wait_cpu` | 0.014 µs | 855 µs |
| culprit | none | **`sh` pid 346290, all 100 messages** |
| `culprit_attributed_pct` | 0 | **100.0** |

One event of the noisy run:

```json
{"event":"message","tid":346300,"cpu":3,"symbol":"TSLA","latency_us":940.578,
 "queued_us":84.496,"wait_cpu_us":855.502,"kernel_us":0.580,
 "culprit":{"comm":"sh","pid":346290,"tid":346290,"cpu":3,"ran_us":855.502},
 "culprits_ran_us":855.502}
```

And its Sample:

```json
"top_culprits":[{"comm":"sh","pid":346290,"tid":346290,"ran_us":85532.770,"messages":100}],
"culprit_attributed_pct":100.0
```

The pid named is the busy loop's own pid, and all of `wait_cpu` is put on it.

## What it shows

A2 said the consumer of a noisy-neighbour run was waiting for a CPU; A3 names
the task it was waiting behind, which is what B (fix ranking) needs: "move
pid N off CPU 3" is a fix someone can act on.

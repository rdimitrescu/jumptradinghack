# µblame: `git blame`, but for microseconds

The required observer attaches to a process and prints, every second, how many
syscalls it made and how long they took. We built it, checked it against strace,
and used it to answer the three questions. On the way we found where a syscall
histogram is blind, so we extended the observer into **µblame**: it says why
each message was slow, what to fix first, and checks that the fix worked. It does
this without changing a line in the application, and it measures its own cost.

Headline numbers:

- **cpu-intensive/shm: 40 syscalls in 112 s, all of them start-up and exit, while the consumer uses 100 % of a CPU.**
  The syscall histogram does not see the work at all. `--sched` does: `cpu_percent` 100.0, 0 syscalls.
- **Same 10,000 values: `unix` 48 syscalls, `net` 10,039.** The difference comes from the
  code, not the mechanism: `writev`/`readv` batches against one `send`/`recv` per value.
- **io-intensive: one `fsync` per message is the slow bucket.** `--per-syscall`: 2,072 `fsync`
  for 2,072 `recvfrom`, and `fsync` makes up all of the `<1ms` bucket. The IPC choice barely matters.
- **Noisy neighbour: p50 204 µs → 3,365 µs (×16).** µblame puts 100 % of the wait on `stress-ng-cpu`
  and prints the `taskset` command that fixes it.
- **Agent loop: p99 3.53 ms → 431 µs (−88 %),** checked by a rerun. The estimate was 961 µs, so it was conservative.
- **Own cost:** ~105 ns per BPF program run, 1.7 µs per message on market-data,
  +2.8 % median wall time on io-intensive, ~40 ms one-off startup.

![µblame TUI, noisy neighbour: 86 % of the latency is waiting for a CPU, stress-ng-cpu holds the core, and the fix command](docs/img/report/tui-neighbour.png)

Contents: [Build and run](#1-build-and-run) · [Architecture](#2-architecture) ·
[Required observer](#3-required-observer) · [Analysis Q1-Q3](#4-analysis) ·
[Beyond the assignment](#5-beyond-the-assignment-µblame) · [Limits](#6-limits-and-honest-notes) ·
[Environment](#7-environment) ·
[Thought process](#8-thought-process-how-we-got-here) · [How we used an LLM](#9-how-we-used-an-llm)

---

## 1. Build and run

**One command:** `./build_and_run.sh` compiles everything and runs the 18 required
combinations, the interference scenarios, the unit tests and the BPF smoke test (output in
`results/`). The artefacts this report is based on are kept in **`results-final/`**, a copy that
the scripts never overwrite.

```console
./quickstart.sh                            # fresh clone: prerequisites, build, live TUI (io-intensive/unix)
bazel build //...                          # observer: bazel-bin/observer/observer (alias //observer:ublame)
bazel test //...                           # unit tests (no root)
./run.sh <market-data|cpu-intensive|io-intensive> <shm|unix|net> [consumer|producer] [launch|attach]
```

`run.sh` starts the producer, then runs the observer on the chosen role. The default is
launch mode (`observer -- <cmd>`); `attach` is the original `observer <PID>`. The observer
needs root: `run.sh` calls it through `sudo -n` and asks for the password once if the
sudoers rule is missing.

µblame flags (all optional; [docs/features/cli.md](docs/features/cli.md)):

```console
ublame [--latency|--breakdown|--culprit|--rank|--diagnose|--cost|--sched|--per-syscall|--all]
       [--slower-than 1ms] [--symbol IBM] [--tui] [-i 1s] [-d 10s] [-o FILE]  (-- COMMAND | -p PID | PID)

sudo ublame --tui -- ./md-unix-consumer        # live terminal view
sudo ublame --diagnose -- ./md-unix-consumer   # findings + fix ranking at the end of the run
demo/demo.sh [--auto]                          # the 3-minute story, end to end
tools/agent_loop.py                            # finding → fix → rerun → verdict
scenarios/run.sh neighbour|quota|memory|baseline
tools/plot.py results/                         # PNGs (no root)
```

## 2. Architecture

```text
 kernel (eBPF, CO-RE, one skeleton per file)                user space (observer/, C)
 ────────────────────────────────────────────               ─────────────────────────────────────────
 observer.bpf.c  raw_syscalls enter/exit ─► per-CPU stats ─► main.c: every Interval read + delta
                 (required)                 array            → required Sample (JSON line)
 blame.bpf.c     sys_exit of read/recvfrom/readv:            blame.c: latency, p50/p99, breakdown,
   (A1-A3)       read PacketData from user buffer ─► RINGBUF  culprits → "message" events + keys
                 tp_btf sched_wakeup/switch: runnable        rank.c (B), diagnose.c (D): end of run
                 intervals, per-CPU run segments              → "fix_ranking", "finding" lines
 sched.bpf.c     sched_switch/migrate_task  ─► per-CPU ctrs  sched.c   → cpu_time, switches, migrations
 persys.bpf.c    raw_syscalls by syscall nr ─► per-CPU [512] persys.c  → per_syscall top 10
 bpf_enable_stats (no BPF code)                              cost.c    → bpf_run_time_ns per program
                                                                    │
                                                         JSON lines on stdout
                         ┌──────────────────┬──────────────────┼──────────────────┬───────────────┐
                    tools/tui.py      tools/regress.py   tools/agent_loop.py  tools/plot.py   jq / grep
                    (demo, --tui)     (CI gate, E)       (G)                   (H)
```

The rule we kept for every feature: **no flags = the required output, byte for byte**.
Each feature sits behind a flag, and a feature that is off does not load its BPF object.
Extra keys always come after the required ones. Per-message data are separate
`{"event":...}` lines. `stats_test` pins the required line with golden strings, and the
smoke test checks every line on a real kernel in CI.

## 3. Required observer

`observer/observer.bpf.c` hooks `raw_syscalls:sys_enter`/`sys_exit` and filters by the
target's tgid. It stores the entry time per thread and, on exit, counts the call, its error
(`ret < 0`) and its duration bucket (`<10us, <100us, <1ms, <10ms, >=10ms`, edges in
`observer/bucket.h`, shared with the unit test) in a per-CPU array. An exit with no
matching entry (a call already in flight at attach) is an `unmatched_exit`. User space
prints the delta every second and a final partial Sample when the target exits (`pidfd`).

**Verification against strace** ([docs/verification.md](docs/verification.md)):
io-intensive/unix consumer. The observer attaches first, then strace `-c -f -p`.

| Tool | syscalls | unmatched exits | errors |
| ---- | -------: | --------------: | -----: |
| Observer | 30,052 | 1 | 0 |
| strace | 29,776 | n/a | 0 |

The observer counts 276 more (+0.9 %). That is about 0.1 s of activity between the two
attaches, and the observer is never lower. strace's breakdown (`fsync` 9,903, `write` 9,968,
`recvfrom` 9,903) shows one `recvfrom` + `write` + `fsync` per update. The 2 errors in
every launch-mode run are explained by `--per-syscall` and strace: the loader's
`access("/etc/ld.so.preload")` → `ENOENT` and `ioctl(1, TCGETS2)` → `ENOTTY`.

## 4. Analysis

Totals are sums over all Samples of a run (`results/*.json`). Histogram columns:
`<10us <100us <1ms <10ms >=10ms`.

**Consumer**

| Workload | IPC | samples | syscalls | errors | unmatched | histogram |
| -------- | --- | ------: | -------: | -----: | --------: | --------- |
| market-data | shm | 1 | 40 | 2 | 0 | 36 3 1 0 0 |
| market-data | unix | 1 | 139 | 2 | 0 | 133 5 1 0 0 |
| market-data | net | 1 | 139 | 2 | 0 | 114 24 1 0 0 |
| cpu-intensive | shm | 112 | 40 | 2 | 0 | 33 5 2 0 0 |
| cpu-intensive | unix | 24 | 48 | 2 | 0 | 33 13 1 0 1 |
| cpu-intensive | net | 14 | 10,039 | 2 | 0 | 9966 71 1 1 0 |
| io-intensive | shm | 5 | 40,027 | 2 | 0 | 19897 10126 9986 18 0 |
| io-intensive | unix | 6 | 40,107 | 2 | 0 | 19587 10510 9972 38 0 |
| io-intensive | net | 5 | 40,109 | 2 | 0 | 20026 10076 9997 10 0 |

**Producer**

| Workload | IPC | samples | syscalls | errors | unmatched | histogram |
| -------- | --- | ------: | -------: | -----: | --------: | --------- |
| market-data | shm | 1 | 145 | 2 | 0 | 138 6 1 0 0 |
| market-data | unix | 1 | 249 | 3 | 0 | 237 10 1 0 1 |
| market-data | net | 1 | 248 | 2 | 0 | 146 100 1 0 1 |
| cpu-intensive | shm | 95 | 40 | 2 | 0 | 33 6 1 0 0 |
| cpu-intensive | unix | 13 | 54 | 3 | 0 | 34 18 1 0 1 |
| cpu-intensive | net | 15 | 10,043 | 2 | 0 | 9976 65 1 0 1 |
| io-intensive | shm | 6 | 29,937 | 3 | 0 | 19954 80 9895 7 1 |
| io-intensive | unix | 6 | 20,137 | 3 | 0 | 20002 87 1 0 47 |
| io-intensive | net | 1 | 20,136 | 2 | 0 | 20044 90 1 0 1 |

All 18 rows come from the single final run (`demo/final-run.sh`, launch mode, bare metal; see
[`results/ENVIRONMENT.md`](results/ENVIRONMENT.md)). Launch mode starts the target under the
observer, so every row has 0 unmatched exits and includes the ~35-40 syscalls of process start-up.

Workload sizes matter for comparisons: market-data sends 100 updates (~5 ms). cpu-intensive
sends 10,000 values for unix/net, but cpu-intensive/shm is built with 50,000 values and a
5,000 Collatz batch (against 3,000), about 8× the work. io-intensive sends 10,000 updates,
with a `write` + `fsync` per update.

### Q1. Which IPC mechanism makes the most system calls? Why?

![syscalls per run by workload and IPC](docs/img/report/q1-syscalls-per-ipc.png)

**The sockets, `net` most of all. But the count depends on how the code uses the
mechanism as much as on the mechanism.**

- With sockets every message crosses the kernel. With `shm` the data moves through mapped
  memory, and only synchronization can enter the kernel. market-data shows this most cleanly:
  for 100 messages the shm consumer makes **40** syscalls and the socket consumers make **139**.
  The ~100 extra are one `recv` per message (`--per-syscall`: `recvfrom` 101, the last one
  returns 0 at EOF). The ~40 shared ones are process start-up.
- cpu-intensive: **`net` 10,039 syscalls, `unix` 48, `shm` 40, for the same 10,000 values** (final run; ~35-40 of each are process start-up)
  (shm: 50,000). `net` sends one value per `send`/`recv`. `unix` sends everything with a few
  `writev`/`readv` calls (`IOV_BATCH_LIMIT` 1024), which is ~660× fewer syscalls.
- io-intensive: all three consumers make ~30,000 (3 per update). The sockets do `recv` +
  `write` + `fsync`, and `shm` swaps the `recv` for a `futex`. The file I/O dominates,
  so the IPC choice barely changes the total. Producers differ: shm ~19,900 (≈2 `futex` per
  message, waking the consumer and waiting on a full 100-slot ring), unix ~9,800 (one
  `send` each, 46 calls `>=10ms` blocked on a full socket buffer). The net producer was not caught in
  attach mode: loopback TCP buffers absorb the messages and it exits almost at once.
  Launch mode fixes that.
- The count also depends on the machine. On bare metal with the **HPET** clocksource
  (TSC marked unstable at boot), the vDSO falls back to a real `clock_gettime` syscall. So
  the same io-intensive binary makes **4 syscalls per update instead of 3** (≈39,800 vs
  ≈30,000, [docs/REPORT-alex.md](docs/REPORT-alex.md); `--per-syscall` shows
  `clock_gettime` 2,072 per 2,072 messages). These calls are fast (`<10us`): they inflate the
  count, not the tail.

### Q2. Why does the `shm` variant behave differently from the socket ones?

**No kernel crossing for data. The kernel only sees shm when a thread has to sleep or wake
another one, so a low syscall count tells you nothing about how busy the process is.**

- **cpu-intensive/shm never sleeps.** The consumer busy-polls `produced_count` under a mutex:
  **40 syscalls in 112 s** in the final run (all at start and exit; every other Sample is all zeros). `--sched`
  settles what it is doing: `cpu_percent` 100.0, 0 syscalls, and only involuntary context
  switches (2-12/s), so it is preempted and never blocks. The socket consumer in io-intensive
  uses ~13 % of a core and makes ~4,150 voluntary switches/s ([sched.md](docs/features/sched.md)).

  `--sched` on the cpu-intensive/shm consumer (one Sample):
  ```json
  {"timestamp":1797078607,"pid":1810429,"syscall_count":0,"syscall_errors":0,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[0,0,0,0,0],"cpu_time_ms":2002.0,"cpu_percent":100.0,"context_switches":2,"voluntary_switches":0,"involuntary_switches":2,"cpu_migrations":0}
  ```
- **io-intensive/shm blocks.** It uses a process-shared mutex + condition variable, so
  waiting is a `futex`. The producer has ~9,150 `futex` calls in `<10ms`: it waits for the
  consumer, which is paced by `fsync`.
- **Bug found:** cpu-intensive/shm puts its mutex in shared memory used by two processes but
  initialises it **without `PTHREAD_PROCESS_SHARED`** (io-intensive does set it). It worked
  here, but POSIX does not guarantee it.
- Because shm has no syscall per message, A1-A3 (per-message latency) cannot cover it. That
  would need a uprobe in the consumer.

### Q3. How does the histogram change between `cpu-intensive` and `io-intensive`?

![share of the consumer's syscalls per duration bucket](docs/img/report/q3-duration-share.png)

**cpu-intensive: almost everything is `<10us`. io-intensive: about 30 % of the calls move to
the slow bucket, and those are the `fsync`s.**

| Consumer (final run, bare metal) | <10us | <100us | <1ms | <10ms | >=10ms |
| -------- | ----: | -----: | ---: | ----: | -----: |
| cpu-intensive/net | 99.3 % | 0.7 % | 0.0 % | 0.0 % | 0 |
| cpu-intensive/unix | 68.8 % | 27.1 % | 2.1 % | 0 | 2.1 % |
| io-intensive/shm | 49.7 % | 25.3 % | 24.9 % | 0.0 % | 0 |
| io-intensive/unix | 48.8 % | 26.2 % | 24.9 % | 0.1 % | 0 |
| io-intensive/net | 49.9 % | 25.1 % | 24.9 % | 0.0 % | 0 |
| io-intensive/unix, first run on VMware (for comparison) | 46 % | 20 % | 5 % | **29 %** | 0 |

- cpu-intensive spends its time on Collatz in user space. Each `recv` finds data and returns
  at once (net: 9,966 of 10,039 `<10us` in the final run).
- In io-intensive the slow bucket holds ~9,000 calls (≈ one per update) for **shm, unix and
  net alike**. `--per-syscall` confirms it directly: in a steady 1 s Interval, `fsync` is 2,072
  calls for 2,072 `recvfrom`, and it is **all** of the `<1ms` bucket (2,069 of 2,069) and of
  `<10ms` (3 of 3). `write` makes up the `<100us` bucket and `recvfrom` stays `<10us`
  ([per-syscall.md](docs/features/per-syscall.md)). The slow bucket measures the disk, not the IPC.
- **Reproducibility across two machines:** the same `fsync` lands in `<10ms` on the VMware
  virtual disk and in `<1ms` on bare-metal NVMe. The whole io-intensive run takes ~11 s
  against ~5-6 s ([docs/REPORT-alex.md](docs/REPORT-alex.md)). Syscall counts in cpu-intensive
  match on both machines once start-up is excluded (attach-mode first run: 8 / 15 / 9,990).
- cpu-intensive/unix hides a long wait. The consumer sits ~8 s in a single `readv` waiting
  for the batch. In attach mode that call began before the attach, so it shows up as one
  unmatched exit, not as `>=10ms` ([plot](docs/features/img/plot-cpu-unix-consumer-syscalls-per-sec.png)).
  Batching also makes unix slower than net (≈17 s against 9 s): produce-then-consume
  instead of a pipeline.

![io-intensive unix consumer syscall histogram](docs/features/img/plot-io-unix-consumer-syscall-hist.png)

![io-intensive: per-message latency is the queue behind one fsync per message](docs/img/report/io-intensive-queue.png)

**market-data was too short for attach mode.** It runs for ~5 ms, and the observer (sudo +
BPF load, ~40 ms) arrived after it exited. All six files were empty
(`No such process`). Launch mode (§5.1) fixed this.

---

## 5. Beyond the assignment: µblame

The pitch: *µblame tells you why each message was slow, what to fix first, and checks that
the fix actually worked, without changing a line in the application and at a cost it
measures itself.* The features below are the evidence, in story order. Each has a full
write-up in [docs/features/](docs/features/).

### 5.1 Launch mode (`observer -- CMD`), [launch-mode.md](docs/features/launch-mode.md)

- **What:** the observer forks the target, stops it with `SIGSTOP` before `execvp`, attaches
  the BPF programs, then sends `SIGCONT`, so every syscall is seen from `execve` on. The child
  drops back to the invoking user. `run.sh` uses it by default.
- **Measured:** `./run.sh market-data <ipc> <role>`, bare metal.
- **Output:** market-data went from 0 Samples to shm 40 / unix 139 / net 139 consumer syscalls.
  `{"syscall_count":40,"syscall_errors":2,"unmatched_exits":0,...,"syscall_duration_histogram":[31,8,1,0,0]}`
- **Shows:** short processes are now observable, there are no unmatched exits, and the
  shm-vs-socket difference (~100 = one `recv` per message) is visible on the smallest workload.

### 5.2 A1: per-message latency from the packet (`--latency`), [message-latency.md](docs/features/message-latency.md)

- **What:** on the exit of `read`/`recvfrom`/`readv`, `blame.bpf.c` reads the `PacketData`
  from the consumer's buffer (`bpf_probe_read_user`) and computes `now − packet timestamp`
  **in the kernel**. The producer's timestamp is `CLOCK_MONOTONIC`, the same clock as
  `bpf_ktime_get_ns()`, so no clock sync is needed. Both packet layouts are decoded (32 B
  padded, 27 B packed), and events go through a ring buffer. Samples get exact p50/p99/p999/max
  and a log2 histogram.
- **Measured:** market-data/unix 100/100 messages decoded. io-intensive/net 9,998/10,000 (2
  TCP reads split a packet and are counted in `undecoded_reads`). net-iovec `readv`
  9,951/10,000.
- **Output:** `{"event":"message","tid":1107884,"cpu":10,"symbol":"IBM","price":222,"latency_us":71.871}`
- **Shows:** message latency is mostly queueing. In io-intensive every `recv` takes
  microseconds, yet message latency grows from ~0.1 ms to ~5 s over the run, because the
  producer fills the socket and the `fsync`-paced consumer drains it. A syscall histogram cannot show that.

### 5.3 A2: latency breakdown (`--breakdown`), [latency-breakdown.md](docs/features/latency-breakdown.md)

- **What:** each message's latency is split into `queued` (the consumer was busy and had not
  called `recv` yet), `wait_cpu` (runnable but not running, from `sched_wakeup`/`sched_switch`)
  and `kernel` (the rest). The three parts always add up to the latency.
- **Measured:** market-data/unix clean vs two busy loops pinned to the consumer's CPU, bare metal.
  `queued + wait_cpu + kernel == latency` for every message (0 mismatches).

  | market-data/unix | clean | noisy neighbour |
  | --- | ---: | ---: |
  | p50 latency | 316 µs | **3,750 µs** (×12) |
  | avg `wait_cpu` | 0.12 µs | **2,966 µs** |
  | avg `queued` | 324 µs | 792 µs |
  | avg `kernel` | 4.9 µs | 6.2 µs |
- **Shows:** the slowdown is time spent waiting for a CPU, not a slower kernel. In io-intensive,
  >99.9 % of the latency is `queued`: the consumer is the bottleneck.

### 5.4 A3: culprit (`--culprit`), [culprit.md](docs/features/culprit.md)

- **What:** names the task that held the consumer's CPU during its `wait_cpu`. A per-CPU ring
  of the last 32 run segments is clipped to the runnable interval at switch-in. Each event gets
  `culprit` and `culprits_ran_us`, and each Sample gets `top_culprits` and
  `culprit_attributed_pct` (how much of the wait has a name).
- **Measured:** busy loop `sh` (pid 346290) pinned to the consumer's CPU 3, VMware dev machine.
  It was also checked on the CI runner, where the producer shares the CPU and is named for 100 %.
- **Output:** `"culprit":{"comm":"sh","pid":346290,"tid":346290,"cpu":3,"ran_us":855.502}`,
  `"culprit_attributed_pct":100.0`, all 100 messages.
- **Shows:** the pid named is the one we started as the neighbour, so the fix ("move pid N
  off CPU 3") is something a person can act on.

### 5.5 D + B: findings and fix ranking (`--diagnose`, `--rank`), [diagnose.md](docs/features/diagnose.md), [fix-ranking.md](docs/features/fix-ranking.md)

- **What:** B computes, for each culprit, the counterfactual p99 with its time removed, and
  prints a ranked `fix_ranking` line. D classifies the whole run into one JSON finding per cause,
  with evidence, a runnable `fix` command and B's expected p99. If culprits cover ≥ 50 % of
  `wait_cpu` it reports `cpu_contention`. Otherwise it reports `cpu_quota_throttling`, confirmed by
  reading the cgroup v2 `cpu.max`. Thresholds were calibrated on the recorded scenarios.
- **Measured:** noisy neighbour, then the same run without it (B). Clean, neighbour and 1 %
  quota (D), plus unit tests `rank_test` and `diagnose_test`.
- **Output:**
  ```json
  {"event":"finding","finding":"cpu_contention","culprit":{"comm":"sh","pid":386691},
   "evidence":{"messages":100,"messages_affected":100,"wait_cpu_share_pct":68.9,"culprit_attributed_pct":100.0},
   "fix":"taskset -a -cp 0-2,4-19 386691","expected_p99_us":{"before":297.165,"after":145.035},"confidence":"estimate"}
  ```
- **Shows:** B estimated p99 568.9 → 118.2 µs, and the rerun without the neighbour measured
  79.9 µs. The estimate caught 92 % of the drop and erred on the conservative side (indirect
  queueing is not removed). A clean run gives no finding. The quota run gives
  `cpu_quota_throttling` with `culprit: null` and the `cpu.max` fix, even though A3 still names
  whoever happened to run on the core.

#### What `--diagnose` tells you now (diagnose-insights, DI1-DI11)

One finding line answers, for each cause: **what** (`cpu_contention`, `cpu_quota_throttling`,
or `slow_consumer` naming the syscall), **who** (the culprit grouped by command, with all its
pids, or the cgroup), **where the tail went** (`breakdown_p99_us`: queued / wait_cpu / kernel of
the slowest messages), **how much this fix buys** (`expected_p99_us.after` per finding,
`explained_pct`, and `impact` graded high / medium / low, findings sorted by it), **what to run**
(`fix`, or advice text for a code change that the agent loop refuses), **the scheduler's view**
(`evidence.sched`) and **what µblame itself cost** (`evidence.observer`).

- **Example line** (real run, two busy loops on the consumer's CPU 7, shortened):
  ```json
  {"event":"finding","finding":"cpu_contention","cpu":7,"culprit":{"comm":"sh","pid":788681,"pids":[788681]},
   "evidence":{"messages_affected":100,"wait_cpu_share_pct":97.8,"culprit_attributed_pct":100.0,
     "breakdown_p99_us":{"queued":8.9,"wait_cpu":3523.6,"kernel":5.9},"explained_pct":96.1,
     "observer":{"ns_per_message":4525.0,"share_of_latency_pct":0.128},...},
   "fix":"taskset -a -cp 0-6,8-19 788681","expected_p99_us":{"before":3537.598,"after":136.315},
   "impact":{"gain_us":3401.3,"gain_pct":96.1,"grade":"high"},"confidence":"estimate"}
  ```
- **What it shows:** the slowest messages were 99.6 % waiting for a CPU, one command was on
  that CPU for all of it, moving it should take the p99 from 3.54 ms to 136 µs, and the observer
  cost 0.13 % of the latency it measured. On io-intensive the same flag says something else
  entirely: 99.9 % of the latency is queued because the consumer `fsync`s once per message
  (≥ 892 µs each), so the fix is a code change, not a `taskset`.
- **Checked on 18 real runs** (CPU 7, concurrent with other workers' runs): clean market-data 3 of
  3 silent; neighbour 3 of 3 `cpu_contention` (`high`, 67-96 %); 1 % quota 3 of 5 throttled, each
  `cpu_quota_throttling`, the other 2 rightly silent; quota + neighbour: throttled runs get the
  quota finding alone (A3 covers 88-94 % of the wait with the busy loops, so the name alone would
  have blamed them), unthrottled runs get `cpu_contention`; io-intensive and its memory-limited
  run get `slow_consumer` (`fsync`) and no CPU finding. Table in
  [diagnose.md](docs/features/diagnose.md#calibration-rerun-on-real-runs-di11-59).

### 5.6 C: own cost (`--cost`), [own-cost.md](docs/features/own-cost.md)

- **What:** `bpf_enable_stats(BPF_STATS_RUN_TIME)`. Every Sample gets `bpf_run_time_ns`,
  `bpf_run_cnt`, ns per syscall, ns per message, and a per-program table. A with/without
  benchmark is in `docs/scripts/overhead-bench.sh`.
- **Measured:** VMware VM, `--breakdown --cost`, 5 runs each.

  | workload | without (mean ± sd) | with (mean ± sd) | overhead (median) | startup |
  | --- | ---: | ---: | ---: | ---: |
  | io-intensive | 10,997.8 ± 102.4 ms | 11,754.9 ± 1,167.0 ms | +2.8 % | 38.5 ms |
  | market-data | 4.3 ± 0.5 ms | 4.6 ± 0.3 ms | +7.0 % (+0.3 ms) | 40.8 ms |
- **Output:** `"bpf_run_time_ns":167607,"bpf_run_cnt":1361,"bpf_ns_per_syscall":1205.8,"bpf_ns_per_message":1676.1,"bpf_progs":{...}`
- **Shows:** ~105 ns per program run. That is 1.7 µs per message on market-data (~3 % of p50)
  and 0.02 % on io-intensive. The tracepoints run machine-wide and filter by tgid, so most of
  the cost is A1's `blame_sys_exit` and A2's `sched_*` programs firing for other processes.

### 5.7 G: agent loop, [agent-loop.md](docs/features/agent-loop.md)

- **What:** `tools/agent_loop.py` runs the consumer with `stress-ng --cpu 2` on its core under
  `--diagnose` and reads the finding. The "agent" applies the `fix` only if it matches an
  allowlist (`taskset` on the user's own process, `cpu.max` on the user's own cgroup). Then
  µblame reruns and judges. µblame never applies a fix itself.
- **Measured:** bare metal, two consecutive runs.

  | Run | p99 before | estimate | p99 after | verdict |
  | --- | ---: | ---: | ---: | --- |
  | 1 | 3.53 ms | 961 µs | **431 µs** (−88 %) | FIXED, no findings left |
  | 2 | 4.43 ms | 1.74 ms | **414 µs** (−91 %) | FIXED, no findings left |
- **Output:** `{"event":"fix_verdict","finding":"cpu_contention","fix":"taskset -a -cp 0-14 1737727","p99_before_us":3526.155,"p99_estimated_us":961.088,"p99_after_us":430.921,"gain_pct":87.8,"verdict":"FIXED","findings_left":[]}`
- **Shows:** the finding works as written: run its command and the problem goes away. The
  estimate is conservative because B removes one stress-ng worker and the agent moves both.

![agent loop: p99 before, µblame's estimate, after the fix](docs/img/report/agent-loop.png)

### 5.8 F: interference scenarios, [scenarios.md](docs/features/scenarios.md)

- **What:** `scenarios/run.sh baseline|neighbour|quota|memory` runs the same pair under one kind of
  interference at a time (stress-ng on the core, `systemd-run --user` cgroup with `CPUQuota=1%` or
  `MemoryMax=6M`) and records it under µblame. Recordings are in `results/scenarios/`.
- **Measured:** bare metal, market-data/unix 100 messages, io-intensive/unix 10,000.

  | Scenario (final run) | p50 | p99 | avg queued | avg wait_cpu | avg kernel |
  | --- | ---: | ---: | ---: | ---: | ---: |
  | baseline (market-data) | 204 µs | 359 µs | 200 µs | **0.0 µs** | 3.9 µs |
  | neighbour (stress-ng ×2) | 3,365 µs | 3,545 µs | 465 µs | **2,902.6 µs** | 4.1 µs |
  | quota 1 % | 199,039 µs | 298,810 µs | 1,010 µs | **186,114.0 µs** | 7.6 µs |
  | memory 6 MB (io-intensive) | 88,050 µs | 140,788 µs | 87,537 µs | **381.3 µs** | 5.8 µs |

  ![per-message latency and the breakdown in the three market-data scenarios](docs/img/report/scenarios-latency-and-why.png)
- **Shows:** each kind of interference moves a different part of the breakdown. The neighbour adds
  milliseconds of `wait_cpu`. The quota adds hundreds of ms, with p50 ≈ two 100 ms quota periods.
  The memory limit does not bite this workload, and µblame shows no change (no false blame).
  With A3, culprits cover 100 % of the wait for the neighbour but ~13 % under quota. That
  coverage rule became D's contention-vs-throttling split.

### 5.9 E: regression gate on syscalls per message, [regression-test.md](docs/features/regression-test.md)

- **What:** `tools/regress.py record|check` runs the io-intensive pair under the observer with
  **no feature flags**, divides Σ `syscall_count` by the messages written, and fails if the result
  exceeds the baseline by more than 10 %. Exit 0 pass, 1 regression, 2 setup error. CI:
  `.github/workflows/regress.yml`.
- **Measured:** baseline net-iovec, 3 runs, 20,266 syscalls each (±1, also with 4 busy loops
  next to the consumer). Candidate net-sock: 30,108.
- **Output:**
  ```text
  REGRESSION net-consumer: io-net vs baseline net-iovec (tolerance +10%)
    syscalls/msg       2.03 ->     3.01  (x1.49)  limit 2.23  FAIL
    wall time          0.3s ->     0.3s  (informational, noisy: never gates)
  ```
- **Shows:** counts are deterministic and timings are not. The regression is invisible in wall
  time (0.3 s both ways) and caught by counts: exactly one extra `recv` per message (9,842 ≈
  10,000 − 10,000/64).

### 5.10 I05/I06: CPU time, context switches, migrations (`--sched`), [sched.md](docs/features/sched.md)

- **What:** `sched.bpf.c` on `sched_switch` and `sched_migrate_task`. It reports `cpu_time_ms`,
  `cpu_percent`, voluntary and involuntary switches and `cpu_migrations`. Slices still open at
  sample time are counted, so a busy-poller shows its full CPU time.
- **Measured:** bare metal, consumers launched by the observer, plus the neighbour scenario.

  | Consumer | syscalls/s | cpu_percent | switches/s (vol / invol) | migrations/s |
  | --- | ---: | ---: | --- | ---: |
  | cpu-intensive/shm | 0 | 100.0 | 0 / 2-12 | 0-2 |
  | io-intensive/unix | ~8,300 | 12.5-13.8 | ~4,140 / 3-20 | 22-110 |
  | io-intensive/unix + neighbour | ~3,950 | 4.7-5.4 | ~1,980 / 0-1 | 0-1 (pinned) |
- **Shows:** it settles Q2 (busy-poll at 100 % with zero syscalls). Under a neighbour, the
  io-intensive consumer loses half its throughput with almost no involuntary switches: it
  blocks before its slice ends and pays in `wait_cpu` after each wakeup.

### 5.11 I01: per-syscall breakdown (`--per-syscall`), [per-syscall.md](docs/features/per-syscall.md)

- **What:** `persys.bpf.c` keeps count, errors and the 5-bucket histogram per syscall number.
  Each Sample shows the top 10 by count plus every syscall that returned an error. Names come
  from a table generated from `<asm/unistd_64.h>`.
- **Measured:** io-intensive/unix consumer, steady 1 s Interval, bare metal.

  | syscall | count | <10us | <100us | <1ms | <10ms |
  | --- | ---: | ---: | ---: | ---: | ---: |
  | write | 2,086 | 12 | 2,074 | 0 | 0 |
  | recvfrom | 2,072 | 2,023 | 49 | 0 | 0 |
  | fsync | 2,072 | 0 | 0 | **2,069** | 3 |
  | clock_gettime | 2,072 | 2,062 | 10 | 0 | 0 |
- **Shows:** it turns Q3's and Q1's deductions into measurements: the slow bucket is `fsync`,
  `clock_gettime` is a real syscall under HPET, and the required `syscall_errors` are start-up
  `access`/`ioctl`, not the message path.

### 5.12 P: the µblame CLI, [cli.md](docs/features/cli.md)

- **What:** one grep-like command (`getopt_long`, unit-tested in `cli_test`). Features are flags
  and imply what they need (`--culprit` → `--breakdown` → `--latency`). There are filters
  (`--slower-than`, `--symbol`, which only drop event lines) and output options (`-i`, `-d`, `-o`, `--tui`).
- **Measured:** `--slower-than 400us` printed 48 of 100 messages, all ≥ 400 µs. `--bogus` → exit 2.
  No flags → 1 Sample with only the required keys.
- **Shows:** the product is pipe-friendly JSON lines that people (`jq`), CI (E) and agents (G)
  all consume the same way.

### 5.13 I: demo TUI (`--tui`, `tools/tui.py`), [demo-tui.md](docs/features/demo-tui.md)

- **What:** a thin, read-only live view of the JSON stream (it can also replay recordings). Panels:
  latency, where the time went, culprits with coverage (warns "quota throttling?" under 50 %),
  the required histogram, slowest messages, findings and fixes. `ublame --tui` starts it as the
  invoking user, not as root.
- **Measured:** `--once`/`--replay` on the scenario recordings, plus live runs in a pseudo-terminal.
- **Output:** noisy neighbour (contention, culprit named, fix command), CPU quota (throttling, no task to blame, cgroup fix), io-intensive (the consumer is too slow for the feed):

  ![TUI, CPU quota](docs/img/report/tui-quota.png)

  ![TUI, io-intensive](docs/img/report/tui-io.png)
- **Shows:** neighbour: 83 % "waiting for a CPU", `stress-ng-cpu` on 100 of 100 messages,
  coverage 100 %. Quota: 99 % waiting, but coverage of only ~12-24 %, and the TUI flags it.

### 5.14 H: plots (`tools/plot.py`), [plot-script.md](docs/features/plot-script.md)

- **What:** turns any JSON-lines run into PNGs: the syscall histogram, syscalls per second, the
  latency histogram (A1) and the latency breakdown (A2). No root needed.
- **Output:** the histogram in Q3 above, and
  [cpu-intensive/net syscalls/s](docs/features/img/plot-cpu-net-consumer-syscalls-per-sec.png)
  (~1,100/s for the whole run) against
  [cpu-intensive/unix](docs/features/img/plot-cpu-unix-consumer-syscalls-per-sec.png) (flat at 0),
  and the [market-data breakdown](docs/features/img/plot-md-unix-consumer-latency-breakdown.png).
- **Shows:** batching against per-value calls over time, and why per-message plots exist: neither
  syscall plot shows anything for the shm busy-poller.

### 5.15 T1-T3: quality, [ci-pipeline.md](docs/features/ci-pipeline.md), [unit-tests.md](docs/features/unit-tests.md), [smoke-test.md](docs/features/smoke-test.md)

- **T1 CI** (`ci.yml`, every push): `bazel build //...` on a clean runner (BPF object and skeleton
  against the runner's Azure kernel), pinned `clang-format` 21.1.8, `shellcheck`. Checked red
  on a deliberately misformatted branch.
- **T2 unit tests** (`bazel test //...`): `stats_test` (golden required JSON line), `bucket_test`
  (both sides of every bucket edge, using the same header as the BPF code), `cli_test`,
  `rank_test`, `diagnose_test`. Breaking the 10 µs edge makes `bucket_test` fail.
- **T3 smoke test** (`smoke.yml` + `docs/scripts/smoke-test.sh`): loads the BPF programs on the
  GitHub runner (kernel 7.0.0-1020-azure), runs `observer -- md-unix-consumer` with and without
  `--latency --breakdown`, and checks that every line is JSON with the required keys. On the
  runner: **139 syscalls, the same as on bare metal**, so counts are deterministic across machines.

---

## 6. Limits and honest notes

- **shm is not covered by A1-A3:** there is no syscall that carries the message. It would need a
  uprobe in the consumer. cpu-intensive sends plain `uint32` values with no timestamp, so it has
  no message events either.
- **x86_64 only** for syscall numbers (packet-read filter, `sysnames.h`).
- **A2's `wait_cpu` is a lower bound** for messages older than the last 64 runnable intervals
  per thread (`"wait_cpu_lower_bound":true`, counted in `breakdown_truncated`). This happens in
  io-intensive, where that latency is almost all `queued` anyway.
- **A3:** only the biggest culprit per message is named. There are 32 segments per CPU, migration
  names the CPU the consumer finally ran on, and IRQ/softirq time is charged to the interrupted task.
- **Culprit names mislead under a CPU quota:** A3 always finds someone on the core. That is why D
  decides on coverage (≥ 50 %) and the cgroup's `cpu.max`, not on the name.
- **B's and D's estimates are conservative:** they remove only direct `wait_cpu`, not the
  queueing it caused. Culprits are grouped by command since DI1 (#49), so `stress-ng --cpu 2`'s two
  workers are removed together; the G runs above (961 µs estimated against 431 µs measured) were
  made before that, when one worker at a time was removed.
- **D with a quota and a neighbour at once (DI9, #57):** on real runs the busy loops fill the
  throttled time, so culprits cover ~90 % of the wait; D now tells throttling apart by the length
  of each wait (half of period − quota) and reports the quota. A real run never produced both
  findings together (only the unit test does), and `evidence.cpu_stat` was never seen on a real
  run: the `systemd-run --scope` is gone when the run ends. D reads cgroup v2 only, reports per
  run, and has no finding for `kernel` time or for a consumer slow in plain CPU work.
- **Own cost is machine-wide:** the tracepoints fire for every process and filter by tgid inside
  BPF. Filtering earlier would make it cheaper.
- **HPET clocksource on the bare-metal machine:** `clock_gettime` is a real syscall there
  (+1 syscall per io-intensive message). stress-ng warns about it, and latencies are still
  consistent run to run.
- **`run.sh` and the observer need root** (`sudo -n` rule for the observer and strace). cgroup
  scenarios run as the user (`systemd-run --user`).
- **Provenance:** the cpu- and io-intensive tables come from attach mode on
  VMware, and several feature measurements come from the VMware dev machine rather than bare metal.
  The final run re-collects everything on one machine in launch mode.

## 7. Environment

| | Machine 1 (dev, first results) | Machine 2 (bare metal, final run) |
| --- | --- | --- |
| Kernel | 7.0.0-1007-vmware | 7.0.0-44-generic |
| CPU | VMware guest, 20 vCPU | AMD Ryzen 7 7735HS, 16 CPUs |
| Disk | VMware virtual disk | NVMe SK hynix |
| Clocksource | TSC (vDSO works) | HPET (TSC marked unstable at boot) |
| libbpf / Bazel | 1.6.3 / 9.3.3 | 1.6.3 / 9.3.3 |
| CI runner | ubuntu-26.04, 7.0.0-1020-azure, libbpf 1.7, clang 21.1.8 | |

Final run: `demo/final-run.sh` (18 combinations in launch mode, the scenarios, `bazel test`, smoke
test). Its exact date, commit, kernel, CPU, clocksource, libbpf and stress-ng versions are in
[`results/ENVIRONMENT.md`](results/ENVIRONMENT.md).

---

## 8. Thought process: how we got here

The project changed shape three times during the day. This section is the order in
which we decided things, and why.

**1. Before the statement (09:30–10:15).** We only knew the topic was eBPF. We set up
the toolchain (clang 21, libbpf, bpftool, then Bazel), ran a hello-world tracepoint, and
wrote down one idea in case the topic was free: a tool that does not stop at a latency
histogram but catches the spikes in the tail and says who caused them (which process held
the CPU, on which core). That idea survived into the final product.

**2. Secure the required part first (10:15–11:10).** The statement was fixed (the
observer), so the first goal was the 50 points: Robert completed TODO 1–6, we cross-checked
the counts against `strace -c` (section 3), and ran all 18 combinations. Two things in the
first results shaped everything after:
- market-data produced **empty** files: the run lasts ~5 ms and the observer attached after
  it ended. Instead of changing the workload (not allowed), we changed the observer:
  **launch mode** starts the target stopped and resumes it only after the BPF programs are
  attached (5.1).
- cpu-intensive/shm showed **0 syscalls for a process at 100 % CPU**. A syscall histogram
  is blind to it. That observation is the motivation for the rest of the project.

**3. Choosing what to build beyond the list (11:30–12:30).** The bonus list in the
statement invites many separate metrics; we expected most teams to build a dashboard of
them. We looked at what latency engineers actually lack, from papers and tools:
- aggregation hides the outliers that matter (NSight, NSDI '22), and probe tools require
  you to know where to look;
- tracing tools can inflate the tail they measure (PeeR, OSDI '26; netstacklat, 2026), so
  a tool should state its own cost;
- existing tools answer one question each: runqlat (CPU wait), netstacklat (time in the
  network stack), osnoise (noise on a core), module-style profilers (LatencyScope).

So we aimed at one sentence instead of a list: *µblame says why each message was slow,
what to fix first, and checks that the fix worked, without touching the application, at a
cost it measures itself.* Every feature had to serve that sentence (PLAN.md, section 0):
A1 how late (from the packet), A2 why (queued / waiting for a CPU / kernel), A3 who,
D + B what to do and what it buys, G the check, C the cost. We **rejected**: a TUI full of
separate metrics (others will have it), VMs for scenarios (eBPF on the host cannot see into
a guest; cgroups on the same kernel give the same interference), and a sonification idea
(memorable, not useful).

**4. Decisions that mattered technically.**
- **Same clock, no instrumentation:** the producer already stamps every packet with
  `CLOCK_MONOTONIC`, the clock `bpf_ktime_get_ns()` reads. Reading the packet from the
  consumer's buffer at `recv` exit gives the latency of each message with no change to the
  workload (5.2).
- **The product is the CLI, the TUI only renders it.** JSON lines are what CI (E) and an
  agent (G) can consume; with no flags the output stays byte-identical to the required
  Sample, so grading is unaffected.
- **A name is not a cause.** Under a CPU quota, A3 names whoever happened to run on the
  core. We added *coverage* (how much of the wait the culprits explain) and D uses it to
  tell contention from throttling (5.4, 5.8).
- **µblame judges, the agent acts:** the agent loop only runs allowlisted fixes, and the
  verdict comes from a rerun, not from the estimate.

**5. Working as two people with agents (12:00–16:00).** We wrote the plan
(`docs/PLAN.md`), turned it into GitHub issues with a claim protocol (label + comment, one
owner per issue), set up CI (build, clang-format, shellcheck, unit tests, a BPF smoke test),
and pushed one feature per commit to `main`. Each feature has a write-up in
`docs/features/` with how it was measured; this report is assembled from them.

**6. What went wrong and how we caught it.** Found by running things, not by reading code:
- event lines were printed in the middle of a Sample line (invalid JSON, #48); the smoke test
  now checks that every line parses;
- the TUI said "another task is taking the CPU" in the quota scenario, contradicting D; fixed
  by using coverage and D's finding;
- quitting the TUI killed the observer with SIGPIPE; now it stops cleanly;
- the BPF program grew past the verifier's limit (`E2BIG`) when A2 was added; the packet
  decoder became a global BPF function;
- D reported nothing when a quota and a noisy neighbour hit at the same time (#12);
- `run.sh` briefly refused to run without our passwordless sudo rule, which a grader would
  not have; it now asks for the password once.

## 9. How we used an LLM

We used **Claude Code** (Claude Opus 5.5) as an assistant in the terminal. AI tools were
allowed at this hackathon. The split of the work was:

**Ours**
- **The idea.** Catching the spikes in the latency tail and saying who caused them was our
  idea, written down before the statement was published. We turned it into µblame, "`git blame`
  for microseconds", once we saw that the required syscall observer is blind to it.
- **The architecture and every decision.** What the product is (a CLI whose JSON feeds a TUI,
  CI and an agent), the order of the features, the rule that no flags means the required output
  byte for byte, launch mode, coverage to tell contention from throttling, the agent loop with
  an allowlist, what to cut, when to freeze. Where the assistant proposed options, we chose
  between them, changed them or dropped them.
- **The required part.** TODO 1–6 were written by us.
- **Checking and judging the results.** We ran the scenarios, looked at every screen and
  output, and sent back what was wrong (for example: the TUI verdict that contradicted the
  diagnosis, the misleading "quota?" hint, the unreadable first TUI design, the `run.sh` sudo
  behaviour that would have failed for graders).
- **Organising the work:** the plan, the issues with a claim protocol, the CI, the feature
  freeze.

**The assistant's**
- **Generating the implementation** of the features beyond TODO 1–6 (BPF programs, user-space
  code, scripts, TUI, tests, write-ups) from our specifications, one issue at a time; some
  independent issues ran as parallel sub-agents.
- **Research on request:** related tools and papers (section 8), and a TUI design reference we
  pointed it to.
- **Debugging help:** verifier errors (`E2BIG`), merge conflicts between our parallel pushes,
  and the bugs in section 8.6.
- **Explaining our code back to us,** so that each of us can explain every part.

**How we kept the results trustworthy**
- Nothing was accepted without a measurement on a real workload: required counts against
  strace; `queued + wait_cpu + kernel == latency` for every message; each scenario run more
  than once; the agent loop judged by a rerun, not by the estimate.
- CI runs the build, clang-format, shellcheck, unit tests and a BPF smoke test on every push.
- One sub-agent wrote the report file through the shell after its file tool refused; we
  noticed it in its own report and reviewed the file ourselves.

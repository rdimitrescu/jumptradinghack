# µblame

### Git blame for microseconds

#### Lăcătuș Tudor-Alexandru, Dimitrescu Robert-Sebastian | Group 322CA | Team 12 µblame

<!-- TODO: GIF of the terminal running µblame -->

![µblame running in the terminal](docs/img/report/demo.gif)

---

## Running

From a fresh clone: checks the prerequisites, builds, and opens the live TUI.

```bash
./quickstart.sh
```

The agent demo: µblame finds the problem, the agent applies the fix, µblame checks it (needs root;
works without stress-ng).

```bash
./demo_agent.sh
```

The live TUI on io-intensive: 10,000 messages queued behind one `fsync` each (`--replay` needs no root).

```bash
./demo_tui.sh            # live
./demo_tui.sh --replay   # replays the recorded run
```

Everything: builds and runs the 18 required combinations, the interference scenarios and the tests.
Output goes to `results/`; the artefacts used in this report are in `results-final/`.

```bash
./build_and_run.sh
```

### One workload by hand: `run.sh`

```bash
./run.sh <market-data|cpu-intensive|io-intensive> <shm|unix|net> [consumer|producer] [launch|attach]
```

`run.sh` starts the producer, then runs the observer on the chosen role. The default is launch mode
(`observer -- CMD`); `attach` is the original `observer <PID>`. The observer needs root.

## Testing

### In CI, on every push

- **Build:** `bazel build //...` on a clean runner, BPF object and skeleton included.
- **Style:** `clang-format` on `observer/` and `shellcheck` on the scripts.
- **Unit tests:** `bazel test //...` (bucket edges, the required JSON line, CLI, ranking, diagnosis).
- **BPF smoke test:** loads the BPF programs on the runner's kernel, runs the observer on
market-data/unix and checks that every line is valid JSON with the required keys.
- **Regression gate:** fails if a new version of an app makes more syscalls per message than the
baseline; a deliberately worse version is checked to fail.

### Checks the agents ran

- **Against `strace -c`:** 30,052 syscalls (observer) vs 29,776 (strace, attached later).
- **Breakdown adds up:** `queued + wait_cpu + kernel == latency` for every message.
- **Scenarios** (noisy neighbour, CPU quota, memory, baseline) run more than once each.
- **Agent loop:** every fix is judged by a rerun of the same workload, not by the estimate.

---

## 1. Features

With no flags the output is the assignment's Sample, byte for byte. Each flag loads its own BPF
program only when it is on.


| Flag                | What it adds                                                 |
| ------------------- | ------------------------------------------------------------ |
| `-- CMD` / `-p PID` | launch the target / attach to a running one                  |
| `--latency`         | latency of every message, read from the packet in the kernel |
| `--breakdown`       | splits it into queued / waiting for a CPU / kernel           |
| `--culprit`         | who held the consumer's CPU while it waited                  |
| `--diagnose`        | the finding, the evidence and the command that fixes it      |
| `--rank`            | fix ranking: p99 if each culprit were removed                |
| `--sched`           | CPU time, CPU %, context switches, migrations                |
| `--per-syscall`     | count, errors and histogram per syscall name                 |
| `--cost`            | the observer's own cost                                      |
| `--all`             | everything above                                             |
| `--tui`             | the live view instead of JSON                                |


```bash
sudo ublame --breakdown --slower-than 1ms -- ./md-unix-consumer
```

## 2. The TUI

`--tui` renders the same JSON stream live in the terminal. Read it top-left to bottom-right:
how bad, why, who, what to do.

![TUI on the io-intensive run](docs/img/report/tui-io.png)

```bash
cd market-data/unix-sock
../../bazel-bin/market-data/md-unix-producer >/dev/null &
sudo ../../bazel-bin/observer/observer --tui -- ../../bazel-bin/market-data/md-unix-consumer
```

Without root, replay a recording:

```bash
tools/tui.py results-final/scenarios/neighbour-market-data-unix.json --replay --speed 0.001
```

Keys: `1` overview, `2` messages, `3` help, `space` pause, `t` theme, `q` quit.

## 3. The required observer (TODO 1-6)

The observer attaches to a PID and prints one JSON line per second: syscall count, errors and a
5-bucket duration histogram. Kernel side in `observer/observer.bpf.c`, user side in
`observer/main.c` and `observer/stats.c`.

- **TODO 1, bucket:** `duration_bucket(ns)` maps a duration to `<10µs`, `<100µs`, `<1ms`, `<10ms`,
`>=10ms`. It lives in `bucket.h`, so the BPF program and the unit test use the same thresholds.
- **TODO 2, syscall entry:** only for the target process, store `map[TGID|PID] = bpf_ktime_get_ns()`.
Keyed per thread, so two threads in a syscall at once do not overwrite each other.
- **TODO 3, syscall exit:** look up the entry time; if missing, count `unmatched_exits`; otherwise
compute the duration, delete the entry, add 1 to its bucket and 1 to `errors` if `ret < 0`.
- **TODO 4, thread exit:** on `sched_process_exit` delete the thread's entry, so a syscall that
never returns (e.g. `exit()`) does not stay in the map forever.
- **TODO 5, per interval:** the kernel counters only grow; `stats_sub()` subtracts the previous
read, so each line shows what happened in that second.
- **TODO 6, per CPU:** `stats` is a `PERCPU_ARRAY` (each core counts in its own copy, no locks);
`read_totals()` sums all copies.

**Launch mode** (`observer -- CMD`) starts the target stopped and attaches before its first
syscall, so even market-data (about 5 ms per run) is observed.

## 4. How µblame works

![how µblame measures the latency of each message](docs/img/report/idea.png)

The producer already stamps every packet with `CLOCK_MONOTONIC`. When the consumer calls `recv`,
µblame reads that packet in the kernel and computes `latency = now - timestamp` (same clock, no
sync, no change to the app). The scheduler hooks tell it why the message waited and who held the CPU.

## 5. Results

- **The required observer is blind:** cpu-intensive/shm makes 40 syscalls in 112 s at 100 % CPU.
- **Same data, different code:** unix 48 syscalls vs net 10,039 (cpu-intensive, 10,000 values).
- **Noisy neighbour:** p50 204 µs → 3,365 µs; 86 % of it is waiting for a CPU, all of it explained by stress-ng.
- **Agent loop:** p99 3.53 ms → 0.43 ms (−88 %), verified by a rerun.

![latency of every message and why, in three scenarios](docs/img/report/scenarios-latency-and-why.png)

![agent loop: before, estimate, after](docs/img/report/agent-loop.png)

![syscalls per run by workload and IPC](docs/img/report/q1-syscalls-per-ipc.png)

Every table and the three assignment questions in detail: [docs/REPORT-full.md](docs/REPORT-full.md).

## 6. How we used AI

- **Our ideas:** we came up with the features ourselves. We also left many ideas undrafted and
kept them to ourselves.
- **Issues first:** we used the main agent to turn each larger section into issues. For the
features, for example, we drafted a list, wrote each one as an issue from a template, and then
ran one agent per issue.
- **Orchestration:** we ran the agents in Orca and reviewed each agent's work in the main
orchestrator session.
- **Tool:** Claude Code (Claude Opus 5.5) in the terminal. It generated the implementation from our
issues; the idea, the architecture and every decision were ours. TODO 1-6 we wrote ourselves.
- **We checked the output, not only the tests:** every feature was run on real workloads, and we
sent back what was wrong (a misleading TUI verdict, a demo that hid errors, a `run.sh` that would
have failed for graders without our sudo rule).
- **Tests as a guardrail:** the unit tests let the agents find and fix their own mistakes. An agent
could not push to `main` until its issue was resolved, so finished issues went straight into
`main`.


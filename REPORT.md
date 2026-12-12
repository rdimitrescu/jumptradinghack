<div align="center">

# µblame
### `git blame`, but for microseconds

**eBPF Market Data Observer** · Jump Trading × UPB eBPF Hackathon · 12 December 2026

| Team | Group | Members |
| :--: | :---: | :------ |
| **12 · µblame** | <!-- grupa --> | **Lăcătuș Tudor-Alexandru** · **Dimitrescu Robert-Sebastian** |

*µblame tells you why each market-data message was late, who caused it and what to fix —
then proves the fix worked. Without changing a line of the application.*

</div>

![µblame TUI: a noisy neighbour takes the consumer's core](docs/img/report/tui-neighbour.png)

> **Run it:** `./demo_agent.sh` (find → fix → verify) · `./demo_tui.sh` (live TUI) · **everything:** `./build_and_run.sh` ·
> **artefacts:** [`results-final/`](results-final/) · **every number in detail:** [docs/REPORT-full.md](docs/REPORT-full.md)

---

## 1 · The required observer (TODO 1–6)

The observer attaches to a PID and prints one JSON line per second: syscall count, errors and a
5-bucket duration histogram. Kernel side in [`observer/observer.bpf.c`](observer/observer.bpf.c), user side in
[`observer/main.c`](observer/main.c) and [`observer/stats.c`](observer/stats.c).

- **TODO 1 — bucket:** `duration_bucket(ns)` maps a duration to `<10µs · <100µs · <1ms · <10ms · ≥10ms`.
  It lives in [`bucket.h`](observer/bucket.h) so the BPF program and the unit test use the *same* thresholds.
- **TODO 2 — syscall entry:** only for the target process (`pid_tgid >> 32 == target_tgid`), store
  `map[TGID|PID] = bpf_ktime_get_ns()`. Keyed per **thread**, so two threads in a syscall at once do
  not overwrite each other. A failed insert counts as `start_failures`.
- **TODO 3 — syscall exit:** look up the entry time; if missing → `unmatched_exits`; else
  `duration = now − entry`, delete the entry, `+1` in its bucket, `+1 errors` if `ret < 0`.
- **TODO 4 — thread exit:** on `sched_process_exit` delete the thread's entry, because a syscall that
  never returns (e.g. `exit()`) would otherwise stay in the map forever.
- **TODO 5 — per interval:** the kernel counters only grow; `stats_sub()` subtracts the previous read,
  so each line is *what happened in this second*, not since the start.
- **TODO 6 — per CPU:** `stats` is a `PERCPU_ARRAY` (each core counts in its own copy, no locks);
  `read_totals()` reads all copies and sums them.

**Checked against `strace -c`:** 30,052 syscalls (observer) vs 29,776 (strace, attached later) ·
**launch mode** (`observer -- CMD`) starts the target stopped and attaches before its first syscall,
so even market-data (≈5 ms per run) is observed.

---

## 2 · How µblame works

![how µblame measures the latency of each message](docs/img/report/idea.png)

The producer already stamps every packet with `CLOCK_MONOTONIC`. When the consumer calls `recv`,
µblame reads that packet **in the kernel** and computes `latency = now − timestamp` (same clock, no
sync, no change to the app). The scheduler hooks tell it **why** the message waited and **who** held the CPU.

---

## 3 · Features: one command, every capability behind a flag

With **no flags** the output is the assignment's Sample, byte for byte. Each flag loads its own BPF
program only when it is on.

| Flag | What it adds | Example output |
| ---- | ------------ | -------------- |
| `-- CMD` / `-p PID` | launch the target (seen from its first syscall) / attach to a running one | |
| `--latency` | **latency of every message**, read from the packet in the kernel | `"latency_us": 3364.7` |
| `--breakdown` | splits it: **queued** / **waiting for a CPU** / **kernel** | `"queued_us": 464.9, "wait_cpu_us": 2902.6, "kernel_us": 4.1` |
| `--culprit` | **who held the consumer's CPU** while it waited | `"culprit": {"comm": "stress-ng-cpu", "ran_us": 2976}` |
| `--diagnose` | ★ **the diagnosis**: finding + evidence + the fix command ([§5](#5--the-diagnosis-report)) | `"finding": "cpu_contention", "fix": "taskset -a -cp 0-14 …"` |
| `--rank` | **fix ranking**: p99 if each culprit were removed | `"p99_after_us": 1283, "gain_pct": 41` |
| `--sched` | CPU time, `cpu_percent`, voluntary / involuntary switches, migrations | `"cpu_percent": 100.0` |
| `--per-syscall` | count, errors and histogram **per syscall name** | `"fsync": {"count": 2072, …}` |
| `--cost` | **the observer's own cost** (BPF run time) | `"bpf_ns_per_message": 1700` |
| `--all` | everything above | |
| `--slower-than T`, `--symbol S` | filters: only slow messages / one symbol | |
| `-i`, `-d`, `-o`, `-q`, `-v` | interval, duration, output file, quiet, verbose | |
| `--tui` | ★ **the live view** instead of JSON ([§4](#4--the-tui)) | |

```bash
sudo ublame --breakdown --slower-than 1ms -- ./md-unix-consumer | jq 'select(.event=="message")'
```

---

## 4 · The TUI

`--tui` renders the same JSON stream, live, in the terminal. Read it top-left to bottom-right:
**how bad → why → who → what to do.**

![TUI on the io-intensive run](docs/img/report/tui-io.png)

**What it includes**

| Panel | Shows |
| ----- | ----- |
| Message latency over time | every message's latency (braille chart) + a **cause strip**: what dominated at each moment |
| Now | p50 / p99 / max · **WHY** in % with a one-line verdict · syscalls · CPU % · cost |
| How latency is distributed | messages per latency range, p50 and p99 marked |
| Culprits | who held the core, for how long, and how much of the wait they explain |
| Slowest messages | each with its breakdown bar and culprit |
| Diagnosis & fixes | the findings and the fix ranking ([§5](#5--the-diagnosis-report)) |

**How to use it**

```bash
cd market-data/unix-sock
../../bazel-bin/market-data/md-unix-producer >/dev/null &
sudo ../../bazel-bin/observer/observer --tui -- ../../bazel-bin/market-data/md-unix-consumer
# or, no root: replay a recording
tools/tui.py results-final/scenarios/neighbour-market-data-unix.json --replay --speed 0.001
```

Keys: `1` overview · `2` messages · `3` help · `space` pause · `t` theme · `q` quit.

---

## 5 · ★ The diagnosis report

**The most important output of µblame.** At the end of a run, `--diagnose` reads every message and
answers in one JSON line: **what is wrong, the evidence, the exact command that fixes it, and the p99
it should buy.** The same line serves a person, a CI job and an agent.

| Finding | When | Fix µblame prints |
| ------- | ---- | ----------------- |
| `cpu_contention` | the consumer waited for a CPU **and** a named task explains that wait | `taskset -a -cp <other cores> <pid>` — move the culprit off the core |
| `cpu_quota_throttling` | the consumer waited for a CPU **but** nobody explains it, and its cgroup has a `cpu.max` | `echo 'max 100000' > …/cpu.max` — lift the quota |
| `slow_consumer` | the messages waited in the **queue**: the consumer is too slow for the feed | names the syscall that makes it slow (e.g. one `fsync` per message) |

**Real finding** (noisy neighbour on CPU 15):

```json
{"event":"finding", "finding":"cpu_contention", "cpu":15,
 "culprit":{"comm":"stress-ng-cpu","pid":1701066},
 "evidence":{"messages_affected":100, "wait_cpu_share_pct":65.4, "culprit_attributed_pct":100.0},
 "fix":"taskset -a -cp 0-14 1701066",
 "expected_p99_us":{"before":2171.6, "after":1283.1}, "confidence":"estimate"}
```

**A name is not a cause.** Under a 1 % CPU quota, whoever happened to run on the core gets named — but
explains only 0.7 % of the wait. µblame sees that and reports **throttling**, not a false culprit:

![TUI: CPU quota, the cgroup is the cause](docs/img/report/tui-quota.png)

**Why it matters:** each interference moves a different part of the latency, and the diagnosis follows it.

![latency of every message and why, in three scenarios](docs/img/report/scenarios-latency-and-why.png)

---

## 6 · ★ The agent loop: fix it, then prove it

`tools/agent_loop.py` closes the loop on the diagnosis. **µblame judges, the agent acts.**

1. µblame runs the consumer next to a noisy neighbour and writes the finding.
2. The **agent** reads only that JSON line and runs its `fix` — but only from an **allowlist**
   (`taskset` on the user's own processes, `cpu.max` of the user's own cgroup).
3. µblame **reruns** the same workload and gives the verdict.

```
µblame  p99 3.53 ms  ▲ cpu_contention: stress-ng-cpu on CPU 15
µblame  fix: $ taskset -a -cp 0-14 1737727      estimate: p99 → 961 µs
 agent  applying: $ taskset -a -cp 0-14 1737727
µblame  rerun after the fix…
verdict FIXED: p99 3.53 ms → 431 µs (−88%)      no findings left
```

![agent loop: before, estimate, after](docs/img/report/agent-loop.png)

Any agent (an LLM included, `--agent CMD`) gets the same input and is judged by the same rerun.

---

## 7 · The assignment questions

![syscalls per run by workload and IPC](docs/img/report/q1-syscalls-per-ipc.png)

- **Q1 — which IPC makes the most syscalls?** The sockets: one `send`/`recv` per message
  (cpu-intensive/net **10,039**). But the code matters as much as the mechanism: cpu-intensive/unix
  batches with `writev`/`readv` and makes **48** for the same 10,000 values.
- **Q2 — why is shm different?** Data moves through shared memory: no syscall per message, only a
  `futex` when someone must sleep. cpu-intensive/shm makes **40 syscalls in 112 s at 100 % CPU**
  (all start-up) — a syscall observer is blind to it; `--sched` shows `cpu_percent 100`.
- **Q3 — cpu- vs io-intensive?** cpu-intensive: almost all syscalls `<10µs`. io-intensive: a quarter
  of them move to the slow bucket — **one `fsync` per message** (`--per-syscall`), the same for shm,
  unix and net. The latency is the queue behind that `fsync`:

![share of syscalls per duration bucket](docs/img/report/q3-duration-share.png)

![io-intensive: latency is the queue behind one fsync per message](docs/img/report/io-intensive-queue.png)

Full tables, both machines and every bonus in detail: [docs/REPORT-full.md](docs/REPORT-full.md).

---

## 8 · How we built it

<!-- scrie aici (4-6 rânduri, OBLIGATORIU: procesul de gândire + cum ați folosit LLM-ul).
Idei: ideea voastră înainte de enunț (vârfurile din coadă + cine le cauzează) → întâi cele 50 de
puncte, verificate cu strace → am văzut că observer-ul de syscalls e orb → µblame → plan, issues,
CI, freeze. LLM: Claude Code ca asistent; voi ați decis arhitectura și ați verificat totul pe
workload-uri reale. Varianta lungă e în docs/REPORT-full.md §8–9. -->

---

## 9 · Cost and limits

- **Cost, measured:** ~1.7 µs of BPF per message, +2.8 % wall time on io-intensive, ~40 ms start-up.
- **shm is not covered** by the per-message latency: no syscall carries the message (a uprobe would).
- **Fix estimates are estimates** — that is why the agent loop verifies them with a rerun.
- More: [docs/REPORT-full.md §6](docs/REPORT-full.md).

# D: Structured findings (`--diagnose`, #12)

## What it does

A1-A3 give a breakdown and a culprit name per message. D reads the whole run and
answers in one line what was wrong, with the evidence, a fix and the expected gain.
The same JSON line format serves people, CI and agents (G):

```json
{"event":"finding","finding":"cpu_contention","target_pid":788689,"cpu":7,
 "culprit":{"comm":"sh","pid":788681,"pids":[788681]},
 "evidence":{"messages":100,"messages_affected":100,"avg_wait_cpu_us":3445.288,
             "wait_cpu_share_pct":97.8,"culprit_attributed_pct":100.0,"wait_share_pct":100.0,
             "culprit_ran_us":344528.789,
             "sched":{"cpu_percent":11.7,"voluntary":2,"involuntary":2,"migrations":2},
             "breakdown_p99_us":{"queued":8.9,"wait_cpu":3523.6,"kernel":5.9},"explained_pct":96.1,
             "observer":{"ns_per_message":4525.0,"share_of_latency_pct":0.128}},
 "fix":"taskset -a -cp 0-6,8-19 788681",
 "expected_p99_us":{"before":3537.598,"after":136.315},
 "impact":{"gain_us":3401.3,"gain_pct":96.1,"grade":"high"},"confidence":"estimate"}
```

(A real run, DI11 #59: `CPU=7 FLAGS=--diagnose scenarios/run.sh neighbour`, two
`sh` busy loops on CPU 7 with the consumer; line wrapped, keys in printed order.
The keys are explained in [Schema](#schema); the sections below add them one
feature at a time, so their older examples show fewer keys.)

Turned on with **`--diagnose`**, which implies `--culprit` (A3), `--rank` (B),
`--sched` (I05/I06) and `--per-syscall` (I01), so its Samples also carry those
keys (DI6, #54). It also implies `--cost` (C), so each finding can show the
observer's own cost (DI10, #58).
Findings are printed once, **at the end of the run** (Target exit, `-d`, or
Ctrl-C), after the last Sample and after B's `fix_ranking` line. A run with
nothing to report prints no finding line. Without `--diagnose` nothing changes:
no flags still prints the required Sample byte for byte.

Single enable point: `blame_cfg.diagnose` (`observer/blame_api.h`). When it is
on, `blame.c` hands every message to `diagnose_add()`. Filters (`--symbol`,
`--slower-than`) only drop event lines, so they do not change the findings.

## Schema

| Key | Meaning |
| --- | ------- |
| `event` | Always `"finding"`. It is an event line like `"message"` and `"fix_ranking"`. |
| `finding` | `cpu_contention`, `cpu_quota_throttling` or `slow_consumer` (below). |
| `target_pid` | The observed process. |
| `syscall` | `slow_consumer` only: `{"name","per_message","slow_calls"}`, the syscall named, its calls per message and its calls of ≥ 100 µs (`hist[2..4]`). See [slow_consumer](#slow_consumer-queued-behind-a-slow-syscall-di7-55). |
| `cpu` | The CPU the consumer waited on. For contention it is where most of the culprit's messages waited. For a quota it is the CPU most delayed messages ran on. `null` for `slow_consumer`: it is not a CPU cause. |
| `culprit` | `{"comm","pid","pids"}` of the task to move (pid = tgid). Culprits are grouped by `comm` (DI1, #49): `pids` lists every pid seen with that comm (at most 16), `pid` is the first one, kept for older readers. `null` for a quota or a slow consumer: no other task is to blame. |
| `cgroup` | Quota only: `{"path","cpu_max"}`, the cgroup v2 that holds the quota and its `cpu.max`. |
| `evidence.messages` | Messages in the run. |
| `evidence.messages_affected` | Contention: messages where a pid of this comm was the top culprit (throttled messages left out, DI9). Quota: messages with `wait_cpu` ≥ 20 µs. CPU findings only. |
| `evidence.avg_wait_cpu_us` | Average `wait_cpu` over the affected messages (for contention, not throttled ones, DI9). CPU findings only. |
| `evidence.wait_cpu_share_pct` | Σ `wait_cpu` / Σ latency over the run. CPU findings only. |
| `evidence.culprit_attributed_pct` | Σ `culprits_ran_us` / Σ `wait_cpu`: how much of the waiting A3 put a name on. CPU findings only. |
| `evidence.wait_share_pct` | DI9 (#57): this finding's share of the run's Σ `wait_cpu`, the part its fix removes (the same cut as `expected_p99_us.after`). Contention: the group's run time outside throttled messages. Quota: the whole wait of throttled messages plus the wait no culprit covers in the others. Not the same key as `wait_cpu_share_pct` (Σ `wait_cpu` / Σ latency). CPU findings only. |
| `evidence.queued_share_pct`, `avg_queued_us`, `syscall_calls`, `slow_us_per_message_min` | `slow_consumer` only, in place of the CPU keys: Σ `queued` / Σ latency, the average `queued`, the named syscall's calls, and its slow time per message counted at each bucket's lower edge (a lower bound). |
| `evidence.culprit_ran_us` | Contention only: the culprit group's run time on the CPU while the consumer waited (throttled messages left out, DI9). |
| `evidence.cpu_stat` | DI9 (#57), quota only: `{"nr_throttled","throttled_usec"}`, the change in the quota cgroup's `cpu.stat` between the first message and the end of the run: the kernel's own count. Left out when the cgroup is gone at the end: a `systemd-run --scope` is removed when the consumer exits, so the launch-mode runs below never had it. A cgroup that outlives the consumer should have it (not verified on a real run). |
| `evidence.sched` | Only when `--sched` ran (always with `--diagnose`): the run totals (DI6) as raw counters, `{"cpu_percent","voluntary","involuntary","migrations"}`. `cpu_percent` = CPU time / wall time from attach to the last Sample. Quota findings add `quota_pct` = `cpu.max` quota / period, in the same unit (% of one CPU). `slow_consumer` adds `voluntary_per_message` = voluntary / messages. See [Scheduler evidence](#scheduler-evidence-di8-56). |
| `evidence.breakdown_p99_us` | `{"queued","wait_cpu","kernel"}`: A2's breakdown averaged over the messages at or above the p99 (at least one), in µs. The three add up to those messages' average latency (DI4, #52). The same for every finding of a run. |
| `evidence.explained_pct` | (`expected_p99_us.before` − `after`) / `before` × 100: the share of the p99 this finding's fix removes. `null` whenever `after` is `null` (DI4, #52). |
| `evidence.observer.ns_per_message` | DI10 (#58): the observer's BPF run time per message over the run: Σ `bpf_run_time_ns` / Σ `messages` of the Samples (C's `bpf_ns_per_message`, over the whole run). Left out if C could not turn on BPF stats. |
| `evidence.observer.share_of_latency_pct` | `ns_per_message` / mean message latency of the run × 100: µblame's own share of the latency it reports. |
| `fix` | A command a person can run, except for `slow_consumer`: there it is advice text for a code change, never a command, and G (`tools/agent_loop.py`) refuses it. Contention: `taskset -a -cp <every other online CPU> <pid>` (`-a`: all its threads), one per pid of the group, joined with `; ` (`taskset -a -cp 0-2,4-19 5121; taskset -a -cp 0-2,4-19 5122`). Quota: `echo 'max <period>' > /sys/fs/cgroup/<path>/cpu.max`. `null` if there is no other CPU. |
| `expected_p99_us.before` | p99 latency of the run (same rank as the Sample's `p99`). |
| `expected_p99_us.after` | p99 after the fix, computed by D for **every** finding (DI2, #50; `diagnose_p99_without_group()`, `observer/diagnose.h`), at the same rank as `before`. Contention: each message loses its culprit group's run time inside its `wait_cpu` (the group's comm, all its pids); the same model as B, so it equals B's `p99_after_us` for that group. Quota: each message loses the part of its `wait_cpu` no culprit covers (`wait_cpu` − `culprits_ran_us`), or all of it in a throttled message (DI9); contention cuts nothing in a throttled message. A first-order estimate: nothing else takes the freed CPU time, no queueing effects. `null` for `slow_consumer` (DI7: no per-message model of the syscall time yet) and if no p99 can be computed. |
| `impact` | `{"gain_us","gain_pct","grade"}` (DI5, #53): what the fix buys at the p99. `gain_us` = `before` − `after`, `gain_pct` = `gain_us` / `before` × 100 (equal to `explained_pct`), `grade` = `high` (≥ 50 %), `medium` (10-50 %) or `low` (< 10 %). With no `after` (`slow_consumer`) the numbers are `null` and the grade is `"unknown"`: never invented. Findings print by `gain_us`, highest first, `unknown` last. See [Impact grade and order](#impact-grade-and-order-di5-53). |
| `confidence` | Always `"estimate"`. Nothing is applied automatically; G re-runs the observer to check the fix. |

## The rules

All thresholds sit in `observer/diagnose.c`. They were calibrated on the recorded
scenarios (`results/scenarios/`, F #14):

| Recorded run | msgs | avg `wait_cpu` | `wait_cpu` / latency | attributed |
| --- | ---: | ---: | ---: | ---: |
| baseline market-data | 100 | 0.1 µs | 0.0 % | – |
| baseline io-intensive | 10,000 | 469 µs | **0.5 %** | 0 % |
| neighbour (stress-ng ×2) | 100 | 5,769 µs | 86.9 % | **100 %** |
| quota 1 % | 100 | 120,149 µs | 99.1 % | **23.5 %** |

1. **Did the consumer wait for a CPU?** The run needs at least 5 messages, an
   average `wait_cpu` of at least 20 µs, and `wait_cpu` making up at least 20 % of
   the total latency. Otherwise there is no finding. The second condition keeps
   io-intensive's baseline silent: its 469 µs of waiting is noise next to 94 ms
   of queueing.
2. **Was the CPU busy with someone else?** If attributed ≥ 50 %, the finding is
   **`cpu_contention`**. One finding is printed per culprit comm (all its pids
   together) that held at least 20 % of all `wait_cpu`, at most 3. The target's
   own pid and the observer are never named. Tasks with different comms are never
   merged.
3. **Otherwise the CPU was mostly free** while the consumer was runnable. That
   happens when its cgroup has a CPU quota and the kernel throttled it (CFS
   bandwidth). D reads `/proc/<pid>/cgroup` and walks up the tree to the first
   `cpu.max` that is not `max`. If one is found, the finding is
   **`cpu_quota_throttling`**. If no quota is found either, nothing explains the
   wait. D then prints a note on stderr and no finding, so it never guesses a
   cause.
4. **Quota and neighbour at once** (DI9, #57, [below](#quota-and-noisy-neighbour-at-once-di9-57)).
   With a quota, a message whose `wait_cpu` is at least half of (period −
   quota) was throttled. Throttled messages are left out of every culprit
   group and their whole wait counts for the quota. If they hold ≥ 20 % of the
   wait (even at coverage ≥ 50 %), or coverage is under 50 %, the run gets
   `cpu_quota_throttling` and also a `cpu_contention` for each group that
   still ran ≥ 20 % of the run's wait in the other messages.

### Thresholds

| Constant (`observer/diagnose.c`) | Value | Rule |
| --- | ---: | --- |
| `DIAG_MIN_MESSAGES` | 5 | fewer messages: no finding |
| `DIAG_MIN_AVG_WAIT_US` | 20 µs | average `wait_cpu` below it: no CPU finding |
| `DIAG_MIN_WAIT_SHARE` | 20 % | Σ `wait_cpu` / Σ latency below it: no CPU finding |
| `DIAG_MIN_COVERAGE` | 50 % | culprits cover at least this much of the wait: contention; less: look for a quota |
| `DIAG_MIN_CULPRIT_SHARE` | 20 % | a culprit group (or the throttled wait, DI9) needs this share of the wait to get a finding |
| `DIAG_MAX_FINDINGS` | 3 | contention findings per run |
| throttle cut (DI9) | (period − quota) / 2 | a message waiting at least this long was throttled |
| `DIAG_SLOW_QUEUED_SHARE` | 50 % | Σ `queued` / Σ latency for `slow_consumer` |
| `DIAG_SLOW_PER_MSG` | 0.5 | calls of the syscall per message |
| `DIAG_SLOW_BUCKET` | `hist[2]` (≥ 100 µs) | more than half of its calls this slow or slower |
| `DIAG_GRADE_HIGH_PCT`, `DIAG_GRADE_MEDIUM_PCT` | 50 %, 10 % | impact grade |

`diagnose_test` has a case for every rule above (DI11 added the ones for
fewer than 5 messages, an average wait under 20 µs, a group under 20 % and
the cap of 3 findings). `DIAG_SLOW_PER_MSG` is the one only checked from the
passing side (`fsync` at 1.00 per message).

### Calibration rerun on real runs (DI11, #59)

The table above was taken from the recorded scenario files, before most of
D's keys existed. Rerun with every rule of today's D: `CPU=7 FLAGS=--diagnose
OUT_DIR=<scratch> scenarios/run.sh <scenario>`, consumer on CPU 7, other workers'
workloads running on the same 20-CPU machine at the same time (timings are noisy).
Busy loops stand in for stress-ng (not installed). The columns are summed from
each run's own message lines.

| Run | Tries | msgs | avg `wait_cpu` | `wait_cpu` / latency | attributed | Findings | p99 before → after (grade) |
| --- | ---: | ---: | ---: | ---: | ---: | --- | --- |
| baseline market-data | 3 | 100 | 0.0 µs | 0.0 % | – | **none** (3 of 3) | – |
| baseline io-intensive | 1 | 10,000 | 124 µs | 0.1 % | 2.6 % | `slow_consumer` (`fsync`, ≥ 892 µs / msg); no CPU finding | 328 ms → `null` (`unknown`) |
| memory io-intensive (`MemoryMax=6M`) | 1 | 10,000 | 133 µs | 0.1 % | 2.6 % | `slow_consumer` (`fsync`); no CPU finding | 533 ms → `null` (`unknown`) |
| neighbour (2 `sh` loops) | 3 | 100 | 363-3,463 µs | 80.9-97.8 % | 100 % | `cpu_contention` (`sh`) in 3 of 3 | 3.54 ms → 136 µs, 455 → 150 µs, 3.56 ms → 160 µs (all `high`, 67-96 %) |
| quota 1 % | 5 | 100 | 11-98 ms when throttled | 98.2-99.7 % | 0.3-1.7 % | `cpu_quota_throttling` in 3; **none** in the 2 not throttled (avg `wait_cpu` 0.0 and 1.0 µs) | 99.3 ms → 387 µs, 39.8 ms → 954 µs, 11.8 ms → 341 µs (all `high`) |
| quota 1 % + neighbour | 5 | 100 | 96-98 ms when throttled | 99.9 % | **87.7-94.0 %** | `cpu_quota_throttling` only in the 2 throttled; `cpu_contention` (`sh`) only in the 3 not throttled | 97.7 ms → 225 µs, 99.5 ms → 232 µs; 722 → 194 µs, 608 → 182 µs, 666 → 162 µs |

What the rerun confirms:

- **No false blame.** The clean market-data runs, and both io-intensive runs
  (whose only CPU wait is 0.1 % of their latency), get no CPU finding. The
  io-intensive ones get `slow_consumer` naming `fsync`, which is correct.
- **Coverage still separates a quota from a neighbour**, except when both are
  there: in the throttled quota+neighbour runs the busy loops ran while the
  consumer was throttled, so A3 covered 88-94 % of the wait, and only DI9's
  throttle cut gives the right answer (the quota, not `sh`). As in #57, a real
  run never printed both findings at once (throttled: quota only; not
  throttled: contention only); both together are covered by `diagnose_test`
  alone.
- **The 1 % quota throttles only sometimes** (3 of 5 alone, 2 of 5 with the
  neighbour): a 100-message burst can fit in one period's 1 ms. Unthrottled runs
  are clean (or plain neighbour runs) and D says so.
- `evidence.cpu_stat` appeared in none of these runs: the `systemd-run --scope`
  is gone by the end of the run, so the key is still unverified on a real run.
- `observer.share_of_latency_pct` was 0.03-0.55 % in 10 of the 13 runs with a
  finding, but 5.5-10.1 % in the three unthrottled quota+neighbour runs: there
  the observer's machine-wide BPF time (39-66 µs per message, against 2.5-4.5 µs
  in the plain neighbour runs) includes `systemd-run`'s startup and other
  workers' syscalls, over a run of only 100 short messages. The finding prints
  the share, so it is visible.

The 50 % split follows the scenarios' finding (#14): in a quota run, A3 still
names whatever ran on the core (`claude`, `orca-ide`), so a name alone would
mislead. The coverage tells the two causes apart. The cgroup is read at the first
message, not at attach, because in launch mode `systemd-run` moves the target into
its scope only after exec.

## slow_consumer: queued behind a slow syscall (DI7, #55)

A2's `queued` is the time a message sat in the socket while the consumer was
still busy with earlier ones. When most of the latency is `queued`, the
consumer is too slow for the message rate. If a syscall it makes for every
message is slow, D names that syscall:

```json
{"event":"finding","finding":"slow_consumer","target_pid":632721,"cpu":null,"culprit":null,
 "syscall":{"name":"fsync","per_message":1.00,"slow_calls":10001},
 "evidence":{"messages":10000,"queued_share_pct":99.6,"avg_queued_us":196617.590,
             "syscall_calls":10001,"slow_us_per_message_min":948.890,
             "sched":{"cpu_percent":3.7,"voluntary":20129,"involuntary":8,"migrations":2,
                      "voluntary_per_message":2.01}},
 "fix":"consumer spends ~949 us per message in fsync; batch or move it off the message path",
 "expected_p99_us":{"before":335895.737,"after":null},"confidence":"estimate"}
```

The rule (constants `DIAG_SLOW_*` in `observer/diagnose.c`) needs all of these:

1. At least 5 messages, and Σ `queued` ≥ **50 %** of Σ latency over the run.
2. The `--per-syscall` run totals (DI6) are there. A run without them (the
   recorded files in `results/scenarios/`, or the C library alone) never gets
   this finding.
3. A syscall is called at least **0.5 times per message**, and more than half
   of its calls are in the `<1ms` bucket or slower (`hist[2..4]`, calls of at
   least 100 µs).
   Waiting syscalls (`poll`, `select`, `epoll_wait`, `nanosleep`, ...) are
   skipped: time in them means the consumer was idle, not slow.
4. If several syscalls qualify, D names the one with the most slow time per
   message. That time is counted from the histogram with each slow call at its
   bucket's **lower edge** (100 µs, 1 ms, 10 ms). The histogram has no sums, so
   `slow_us_per_message_min` and the "~X per message" in `fix` are a
   **lower bound**.

Keys: `syscall` `{name, per_message, slow_calls}` (`slow_calls`: calls in
`hist[2..4]`), and `evidence.queued_share_pct`, `avg_queued_us`,
`syscall_calls` and `slow_us_per_message_min`, plus DI8's `evidence.sched`
with `voluntary_per_message` (voluntary switches / messages). In io-intensive
that is 2.0: the consumer blocks about twice per message, once in `fsync`, and it
is on a CPU only 3.7 % of the time. That is a consumer waiting on I/O, not on
the CPU. `cpu` and `culprit` are `null`.
`expected_p99_us.after` is `null`: there is no model for the gain of a code
change. The rule runs whatever the CPU rules found, so a run can get both a
CPU finding and this one.

**The fix is advice, not a command.** The cure is a change to the consumer's
code (batch the `fsync`, or move it to another thread). The agent loop
(`tools/agent_loop.py`, G) prints the syscall and the advice. It then refuses
with `refusing: slow_consumer's fix is advice for a code change in the
consumer, not a command on the allowlist` and exits with 2, without applying
anything.

### How it was calibrated

It was calibrated on live runs, not on `results/scenarios/`: the recorded files
have no `per_syscall` key, so the rule cannot run on them. Each run used
`--diagnose -i 1s`, with the consumer launched by the observer as
`taskset -c 13 <consumer>` and the producer started first. Other agents' workloads ran
on the machine at the same time. The workloads share
`/tmp/producer_consumer.sock`, so the message counts (100 and 10,000) were checked
to confirm each consumer read from its own producer.

| Live run | msgs | queued / latency | per-message syscalls (run totals) | Finding |
| --- | ---: | ---: | --- | --- |
| baseline market-data/unix (×3) | 100 | 97-98 % | `recvfrom` 1.01 / msg, hist `[100,1,0,0,0]` | **none** |
| baseline io-intensive/unix (×2) | 10,000 | 99.6-99.7 % | `fsync` 1.00 / msg, hist `[0,0,700,9196,105]`; `write`, `recvfrom` all < 100 µs | **`slow_consumer`, `fsync`**, ≥ 925 / 949 µs / msg |
| memory io-intensive/unix (`MemoryMax=6M`, as `scenarios/run.sh memory`) | 10,000 | 99.3 % | `fsync` 1.00 / msg | **`slow_consumer`, `fsync`**, ≥ 961 µs / msg |

market-data is the case that matters for "no false blame". Its latency is almost
all `queued` (the consumer starts after the producer has sent everything), but
`recvfrom` takes under 100 µs, so nothing is slow and nothing is named. In
io-intensive, the ~1 ms `fsync` per message is the consumer's whole budget (15.2 s of
wall time for 10,000 messages), and the backlog grows to ~200 ms of queueing:
the report's Q3 answer, stated by µblame itself.

`diagnose_test` covers four cases: io-intensive's totals give one finding naming `fsync`
and no `taskset`; the same messages without totals give nothing; market-data's
totals give nothing; and a slow `fsync` with little queued gives nothing.

## What D receives per message (DI3, #51)

`blame.c` hands D one `struct diag_msg` per message (`observer/diagnose.h`).
Besides `latency_us`, `wait_cpu_us` and A3's culprit, it carries the rest of
A2's breakdown: `queued_us`, `kernel_us`, and `truncated` (1 when A2 marked
`wait_cpu` as a lower bound, `wait_cpu_lower_bound` on the event line). `queued_us` is
read by the slow-consumer finding (#55, above); the rest are there for the
breakdown evidence (#52). Adding them changed no CPU finding: `diagnose_test` checks
that the noisy-neighbour case prints the same bytes with the breakdown filled,
and a re-run of the three market-data scenarios with `--diagnose` (scratch
output, concurrent with other runs on the machine) gave the recorded verdicts
with the same keys:

| Run | Finding | Numbers |
| --- | ------- | ------- |
| baseline | none | avg `wait_cpu` 0.011 µs, p99 43.6 µs |
| neighbour (two `sh` busy loops on CPU 17; `stress-ng` is not installed) | `cpu_contention`, `sh` | 100 % attributed, p99 2,492 µs → 187 µs |
| quota 1 % | `cpu_quota_throttling` | 99 / 100 affected, `wait_cpu` 99.9 % of latency, 5.2 % attributed |

The 1 % quota throttled the consumer in 2 of 5 runs. In the others it was not
throttled (avg `wait_cpu` 0-1 µs), and D rightly printed no finding.

## How it was checked

Dev machine (20 CPUs, kernel 7.0.0-1007-vmware, VMware), `sudo -n`,
market-data/unix, 100 messages, consumer launched by the observer.

```bash
cd market-data/unix-sock
taskset -c 3 sh -c 'while :; do :; done' &          # noisy neighbour
bazel-bin/market-data/md-unix-producer &
sudo -n bazel-bin/observer/observer --diagnose -- taskset -c 3 bazel-bin/market-data/md-unix-consumer
```

| Run | Findings |
| --- | -------- |
| busy loop (`sh`, pid 386691) on CPU 3 | **exactly one** `cpu_contention`, `culprit` = `sh` pid 386691 (the busy loop), all 100 messages, 100 % attributed. `fix`: `taskset -a -cp 0-2,4-19 386691`. p99 297 µs → 145 µs (B's estimate). Example above. |
| clean, consumer on CPU 3 (avg `wait_cpu` 0.016 µs) | **none** (B's `fix_ranking` line is still printed) |
| `--culprit` only, clean | no finding and no `fix_ranking` line: output as before D |
| quota: `systemd-run --user --scope -p CPUQuota=1%` around the consumer | one `cpu_quota_throttling` (below) |

Every output line parses as JSON. `bazel test //...` includes `diagnose_test`,
which covers the classifier without BPF: clean, neighbour, quota, unexplained
wait, and waiting that is a small share of latency.

The quota run, with the wrapper by hand (output to a scratch file, not `results/`; recorded before DI2, so `after` is `null`, see below):

```json
{"event":"finding","finding":"cpu_quota_throttling","target_pid":387043,"cpu":0,
 "culprit":null,
 "cgroup":{"path":"/user.slice/user-1000.slice/user@1000.service/app.slice/run-p387043-i372287.scope",
           "cpu_max":"1000 100000"},
 "evidence":{"messages":100,"messages_affected":99,"avg_wait_cpu_us":61054.619,
             "wait_cpu_share_pct":99.7,"culprit_attributed_pct":1.0},
 "fix":"echo 'max 100000' > /sys/fs/cgroup/user.slice/user-1000.slice/user@1000.service/app.slice/run-p387043-i372287.scope/cpu.max",
 "expected_p99_us":{"before":61283.441,"after":null},"confidence":"estimate"}
```

In the same run, B's `fix_ranking` ranked "isolate CPU 0 from orca-ide" first
with a 0.7 % gain. Removing a task cannot help here, and D says so: the wait
comes from the quota.

### Expected p99 after the fix, for every finding (DI2, #50)

Before DI2, `after` was B's best fix (`rank_best_p99_after_us()`), so only the
top contention finding had a number; findings 2-3 and quota findings printed
`null`. D now keeps each message's latency, wait and culprit, so it computes the
counterfactual itself, per finding: `diagnose_p99_without_group(comm)` for a
culprit group, `diagnose_p99_without_group(NULL)` for the throttled wait. D no
longer depends on `rank.h`; B's `fix_ranking` line is unchanged.
`diagnose_test` checks two culprit groups with their own `after` (`sh` 1000 →
800 µs, `yes` 1000 → 1000 µs: the slowest messages are `sh`'s), the neighbour
(940 → 85 µs) and the quota (120000 → 21000 µs).

Real runs (dev machine, CPU 5, other workers running workloads at the same time,
market-data/unix with a private socket path, 100 messages):

| Run | B `p99_after_us` (same group) | D `before` → `after` |
| --- | ---: | ---: |
| neighbour: two `taskset -c 5 sh -c 'while :; do :; done'` loops, consumer on CPU 5 | `sh`: 163.852 | 3494.036 → **163.852** (equal) |
| quota: `systemd-run --user --scope -p CPUQuota=1%`, consumer on CPU 5 (throttled on try 2) | `orca-ide`: 91408.506 (−7.9 %) | 99265.797 → **8091.328** (−92 %) |
| clean, consumer on CPU 5 | | no finding |

The quota finding of that run:

```json
{"event":"finding","finding":"cpu_quota_throttling","target_pid":676855,"cpu":5,
 "culprit":null,
 "cgroup":{"path":"/user.slice/user-1000.slice/user@1000.service/app.slice/run-p676855-i678659.scope",
           "cpu_max":"1000 100000"},
 "evidence":{"messages":100,"messages_affected":99,"avg_wait_cpu_us":99091.885,
             "wait_cpu_share_pct":99.9,"culprit_attributed_pct":8.0},
 "fix":"echo 'max 100000' > /sys/fs/cgroup/user.slice/user-1000.slice/user@1000.service/app.slice/run-p676855-i678659.scope/cpu.max",
 "expected_p99_us":{"before":99265.797,"after":8091.328},"confidence":"estimate"}
```

It shows the two fixes side by side: moving the task B ranks first buys 8 %,
lifting the quota buys 92 %. The rest (8 ms) is the culprits' 8 % share of the
wait, which lifting the quota does not remove in this model.

### Run totals for D (DI6, #54)

`--sched` and `--per-syscall` print per-Interval deltas only. For D they also
keep **run totals**: `sched_run_totals()` (`sched_api.h`: CPU time, wall time,
voluntary and involuntary switches, migrations) and `persys_run_totals()`
(`persys_api.h`: count, errors and the 5-bucket histogram per syscall). Both
count from attach up to the **last Sample**, so they equal the sum of the
Interval keys (a Ctrl-C between Samples does not add a partial Interval).
`main.c` hands them to D with `diagnose_set_sched_totals()` and
`diagnose_set_syscall_totals()` just before `diagnose_finish()`. DI8 (#56)
prints the `--sched` totals as `evidence.sched` (below); `slow_consumer` (DI7,
#55, above) reads the syscall totals and adds `voluntary_per_message`.

Checked with a temporary stderr dump of the stored totals (removed before the
commit) against the Samples of the same run. Producer and consumer were pinned
to CPU 15, and other agents' workloads were running on the machine at the same time:

| Run | Samples | `--sched` totals vs sum of Intervals | `--per-syscall` totals vs sum of Intervals |
| --- | ------- | ------------------------------------ | ------------------------------------------ |
| market-data/unix, `-i 1ms` | 3 | cpu 1.9 ms = last `cpu_time_ms`; voluntary 9, involuntary 2, migrations 1: equal | recvfrom 101 (hist `[98,2,1,0,0]`) and every other printed syscall: equal |
| io-intensive/unix, `-i 1s` | 16 | cpu 402.1 ms, wall 15206.5 ms; voluntary 20168, involuntary 15, migrations 1: equal | write 10066, fsync 10001 (hist `[0,0,1297,8700,4]`), recvfrom 10001: equal |

Each Interval prints only the top 10 syscalls (plus any with errors). So a
startup syscall that missed the top 10 in the first Interval is in the totals
but never printed. Summed over every syscall, the totals' counts still equal the
sum of the required `syscall_count` key: 180 = 180 (market-data) and 30148 =
30148 (io-intensive).

### Scheduler evidence (DI8, #56)

Each finding carries the `--sched` run totals as raw counters, next to A1-A3's
evidence. D draws no conclusion from them; they are there to read. Example from
a real quota run (`CPUQuota=1%`, market-data/unix):

```json
"evidence":{...,"sched":{"cpu_percent":5.8,"voluntary":11,"involuntary":3,
                         "migrations":2,"quota_pct":1.0}}
```

Measured on market-data/unix, `--diagnose`, consumer launched by the observer.
Other agents' workloads were running on the machine at the same time, so the
timings are noisy. Neighbour = two `sh` busy loops pinned to CPU 11, with the
consumer pinned to CPU 11 too. Baseline = the consumer pinned to CPU 11 alone; it
has no finding, so its numbers are summed from its Samples.

| Run | Runs | Finding | `involuntary` | `migrations` | `cpu_percent` |
| --- | ---: | ------- | ------------- | ------------ | ------------- |
| Baseline (pinned, CPU 11) | 3 | none | 2, 2, 3 | 3, 2, 3 | 19.8, 21.7, 20.4 |
| Neighbour (2 busy loops, CPU 11) | 4 | `cpu_contention` (`sh`) in all 4 | 2, 3, 1, 1 | 3, 3, 1, 1 | 14.4, 8.9, 10.6, 12.6 |
| `CPUQuota=1%` (`systemd-run --user --scope`) | 2 | `cpu_quota_throttling` on try 2 | 3 | 2 | 5.8 (`quota_pct` 1.0) |

What it shows, on this workload:

- **`involuntary` does not separate neighbour from baseline** (2, 3, 1, 1 vs 2, 2,
  3). The consumer sleeps in `recvfrom` (a voluntary switch) and, once woken,
  waits for the CPU behind the busy loops: that is wakeup latency, not
  preemption, so it never counts as involuntary. The few switches in every
  run come from startup.
- **`cpu_percent` does separate them** (8.9-14.4 vs 19.8-21.7): with the CPU
  shared, the same work stretches over a longer wall time.
- **Under a `systemd-run` quota, `cpu_percent` is not the quota's share.** The
  run's CPU time (6.1 ms) includes ~5 ms of `systemd-run`'s own startup, which runs
  under the same tgid before it execs the consumer and outside the quota. The
  quota try that was not throttled also used 6.4 ms, against ~1.5 ms in the
  taskset baseline. The whole run is ~100 ms, about one CFS period, so even
  the consumer's own share is averaged over a single period.
- **The quota throttled 1 of 2 tries** (the first run's 100 messages all fit
  in the first period's 1 ms of quota).

## Grouping by command (DI1, #49)

`stress-ng --cpu 2` is two worker processes with one name. Ranked per pid, B and
D estimated removing **one** worker while the agent loop (G) moved **both**, so
the estimate and the rerun disagreed (961 µs estimated, 431 µs measured, see
`agent-loop.md`). B (`rank.c`) and D now key culprits by `comm`: the group's run
time is the sum over its pids, B's counterfactual removes all of them, and the
fix moves all of them:

```json
"culprit":{"comm":"stress-ng-cpu","pid":5121,"pids":[5121,5122]},
"fix":"taskset -a -cp 0-2,4-19 5121; taskset -a -cp 0-2,4-19 5122"
```

B's `fix_ranking` fixes read `isolate CPU 3 from stress-ng-cpu (pids 5121, 5122)`
and carry the same `pids` list (one pid still reads `(pid N)`). `rank_test` and
`diagnose_test` check that two pids with one comm form one group whose gain is
removing both, and that different comms stay apart.

`tools/agent_loop.py` accepts the `; `-joined fix: every part must match the
`taskset` allowlist and name a pid the user owns, or nothing is applied. It
applies the finding's own fix only. As a visible fallback it then moves other
processes of the neighbour's session that have the culprit's comm and are still
allowed on the finding's CPU, and lists them in the verdict as `"also_moved"`, so
a gap between estimate and rerun is explained instead of hidden.

Real run (dev machine, CPU 19, other workers running workloads at the same time;
stress-ng is not installed there, so two `taskset -c 19 sh -c 'while :; do :; done'`
loops stood in for it):

```json
{"event":"finding","finding":"cpu_contention","target_pid":574744,"cpu":19,
 "culprit":{"comm":"sh","pid":574731,"pids":[574731]},
 "evidence":{"messages":100,"messages_affected":100,"avg_wait_cpu_us":343.838,
             "wait_cpu_share_pct":80.0,"culprit_attributed_pct":100.0,"culprit_ran_us":34383.755},
 "fix":"taskset -a -cp 0-18 574731","expected_p99_us":{"before":452.476,"after":149.408},
 "confidence":"estimate"}
```

Only one of the two loops is named: market-data sends its 100 messages in one
burst, so the whole run is a single ~3.3 ms wait behind one loop, and A3 names the
same pid for all 100 messages. The agent loop's three runs therefore all used the
fallback (`"also_moved":[<the other loop>]`): p99 4.44 ms → 68 µs, 3.51 ms → 75 µs,
3.47 ms → 42 µs, all FIXED with no findings left, against estimates of 1.13 ms,
205 µs and 189 µs (the estimate covers one loop, the agent moved two). Real
`stress-ng --cpu 2` workers time-slice the core across the run (scenarios doc:
ran/wait 0.52), so both pids should appear in one finding; that acceptance run is
still to be done once stress-ng is installed (#49 stays open for it).

## Where the p99 went (DI4, #52)

A finding said what was wrong but not how much of the tail it accounts for. Two
evidence keys now say it:

- `breakdown_p99_us`: over the slowest messages (latency at or above the run's
  p99, the same rank as the Sample's `p99`; p99 is one of the latencies, so at
  least one message), the average `queued`, `wait_cpu` and `kernel`. A2 splits
  every latency into exactly these three parts, so they add up to the average
  latency of those messages. It is the tail's breakdown, where the Sample's
  `breakdown_avg_us` is the whole Interval's.
- `explained_pct`: (before − after) / before × 100, from the same `after` as
  `expected_p99_us`, so the two never disagree. The rest (100 − `explained_pct`)
  is what this fix leaves in the p99. Since DI2 (#50) every CPU finding has its
  own `after`, so each one says its own share (two culprits of 200 and 0 µs on
  a 1,000 µs p99 read 20.0 and 0.0; a quota 120,000 → 21,000 µs reads 82.5).
  `slow_consumer` has no `after` yet, so it prints `"explained_pct":null`.

`diagnose_test` checks that only the messages at or above p99 are averaged (98
fast + 2 slow messages → the average of the 2 slow ones), that the DI3 case
prints the same bytes apart from the new keys, the shares above, and that
`slow_consumer` carries both keys.

Real run (dev machine, consumer and two `taskset -c 3 sh -c 'while :; do :; done'`
loops on CPU 3, `--diagnose --latency --breakdown`; other workers ran workloads
at the same time, so timings are noisy):

```json
{"event":"finding","finding":"cpu_contention","target_pid":676263,"cpu":3,
 "culprit":{"comm":"sh","pid":675791,"pids":[675791]},
 "evidence":{"messages":100,"messages_affected":100,"avg_wait_cpu_us":8441.201,
             "wait_cpu_share_pct":99.1,"culprit_attributed_pct":100.0,"culprit_ran_us":298410.752,
             "breakdown_p99_us":{"queued":126.8,"wait_cpu":8405.1,"kernel":0.5},
             "explained_pct":34.8},
 "fix":"taskset -a -cp 0-2,4-19 675791","expected_p99_us":{"before":8532.238,"after":5560.781},
 "confidence":"estimate"}
```

Checked against the run's message lines: 2 messages are at or above p99
(8,532.2 µs), their average latency is 8,532.4 µs, and the parts add up to
8,532.4 µs (difference 0.02 µs, within the ±1 µs acceptance). `wait_cpu` is
98.5 % of it. (8,532.2 − 5,560.8) / 8,532.2 = 34.8 %: moving the named loop
explains about a third of the p99 in B's model (this run was before DI2; D's
`after` uses the same model). B removes only the named loop;
the second loop on the same CPU, which A3 did not name (see DI1 above), is
likely much of the rest, though this run does not measure that.

A rerun after rebasing on DI7/DI8 (the keys now follow `sched`) gave
`{"queued":41.2,"wait_cpu":3572.7,"kernel":0.6}` for 2 p99 messages averaging
3,614.4 µs (parts 3,614.5 µs) and `"explained_pct":96.4` (3,614 → 129 µs). Its
culprit was another worker's busy loop that was also pinned to CPU 3.
With DI2 on main, a third run gave `{"queued":191.2,"wait_cpu":1432.2,"kernel":0.7}`
(2 p99 messages averaging 1,624.1 µs, parts 1,624.1 µs) and `"explained_pct":88.2`
from D's own `after` (1,624 → 191 µs), equal to B's `gain_pct` for the same
culprit (88.2).

## Observer cost in each finding (DI10, #58)

`--diagnose` turns on `--cost`. `cost.c` adds every Interval's
`bpf_run_time_ns` and `messages` to run totals, so the totals cover attach up to
the last Sample, as in DI6. `cost_run_totals()` returns them, and `main.c` hands them
to D with `diagnose_set_observer_cost()` before `diagnose_finish()`. Every
finding (all kinds, `slow_consumer` included) ends its `evidence` with
`"observer":{"ns_per_message":…,"share_of_latency_pct":…}`. The numerator is
all of the observer's BPF programs on every CPU (syscall hooks of A1/I01, the
sched hooks of A2/A3/I05), so it is an upper bound on the time µblame adds on
the message's own path.

Checked on the neighbour scenario: market-data/unix, two `sh` busy loops and
the consumer all pinned to CPU 9. Other agents' workloads were running on the
machine at the same time, so latencies are noisy. One Sample per run, so the
finding's `ns_per_message` must equal the Sample's `bpf_ns_per_message`:

| Run | Sample `bpf_ns_per_message` | `observer.ns_per_message` | `share_of_latency_pct` | `sys_enter` hook runs | p99 µs |
| --- | --------------------------- | ------------------------- | ---------------------- | --------------------- | ------ |
| 1 | 3020.5 | 3020.5 | 0.342 | 408 | 896 |
| 2 (`-i 60s`) | 4271.7 | 4271.7 | 0.189 | 647 | 2269 |
| 3 (`-i 10ms`, still one Sample) | 10350.4 | 10350.4 | **2.443** | 2671 | 428 |
| 4 | 3669.2 | 3669.2 | 0.934 | 580 | 411 |
| 5 | 4948.8 | 4948.8 | 0.092 | 853 | 5392 |
| 6 | 3633.1 | 3633.1 | 0.110 | 585 | 3345 |
| 7 | 3761.6 | 3761.6 | 0.108 | 631 | 3515 |
| 8 | 2047.9 | 2047.9 | 0.133 | 359 | 1545 |
| 9 (after rebase on DI1/DI7/DI8) | 2672.3 | 2672.3 | 0.576 | not noted | 477 |
| 10 (after rebase on DI4) | 4115.2 | 4115.2 | 0.110 | not noted | 3733 |

The consumer made 180 syscalls in every run (`syscall_count`). The syscall
hooks run for every syscall on the machine and drop other pids, so their
`run_cnt` grows with what other processes do during the run.

Example (run 9, with DI1's `pids` and DI8's `sched` next to it; before DI4, so without `breakdown_p99_us` and `explained_pct`, which now come just before `observer`):

```json
{"event":"finding","finding":"cpu_contention","target_pid":694448,"cpu":9,
 "culprit":{"comm":"sh","pid":687922,"pids":[687922]},
 "evidence":{"messages":100,"messages_affected":100,"avg_wait_cpu_us":376.768,
             "wait_cpu_share_pct":81.3,"culprit_attributed_pct":100.0,
             "culprit_ran_us":37676.759,
             "sched":{"cpu_percent":13.2,"voluntary":2,"involuntary":1,"migrations":1},
             "observer":{"ns_per_message":2672.3,"share_of_latency_pct":0.576}},
 "fix":"taskset -a -cp 0-8,10-19 687922",
 "expected_p99_us":{"before":477.143,"after":148.469},"confidence":"estimate"}
```

`ns_per_message` equals the Sample's `bpf_ns_per_message` in every run. The
share is 0.09-0.58 % in 8 of 10 runs. It reached 0.93 % and 2.44 % in the two
runs with the lowest p99, about 420 µs, where the neighbour delayed the consumer
least. In run 3 the syscall hooks also ran 2671 times instead of 400-850,
because other agents' workloads were making syscalls at the same time. Each
hook run costs about 60 ns, even for a pid it drops. So µblame's own cost is a
few microseconds per message, while the delays it blames on the neighbour are
hundreds of microseconds to milliseconds. On a busy machine with short
latencies, that share can pass 1 %. The finding states this share itself, so a
reader can judge it.

## Impact grade and order (DI5, #53)

Every finding now ends with `"impact":{"gain_us","gain_pct","grade"}`, so the
fix that buys the most is the one read first, by a person or by G. D works it
out from the finding's own `expected_p99_us` (DI2): `gain_us` = `before` −
`after`, `gain_pct` = `gain_us` / `before` × 100 (the same number as
`explained_pct`), graded with two constants next to the other thresholds in
`observer/diagnose.c`: `DIAG_GRADE_HIGH_PCT` 50 and `DIAG_GRADE_MEDIUM_PCT` 10.

| grade | `gain_pct` |
| ----- | ---------- |
| `high` | ≥ 50 |
| `medium` | 10 to < 50 |
| `low` | < 10 |
| `unknown` | no `after` (`slow_consumer`): `gain_us` and `gain_pct` are `null` |

`diagnose_finish()` writes the findings to a buffer first, then prints them by
`gain_us`, highest first. `unknown` comes last, and ties keep the order they
were found in. Before this change, contention findings came in culprit run
time order. That is not the same thing: a group that ran little in total but
sat in the slowest messages moves the p99 most. `confidence` stays
`"estimate"`, and G's rerun is what confirms the gain.

`diagnose_test` covers this. Three culprit groups are found in run time order
a (3,520 µs), c (2,900 µs), b (1,700 µs), and they print as c (gain 1,890 µs,
94.5 %, `high`), b (800 µs, 40.0 %, `medium`), a (0, `low`). A CPU finding (30
%, `medium`) prints before a `slow_consumer` (`unknown`, null numbers), and
the neighbour case of 940 → 85 µs reads `high` (91.0 %).

**Checked against real runs.** All runs used the market-data/unix consumer and
two `taskset -c 19 sh -c 'while :; do :; done'` loops on CPU 19, with the
producer on CPUs 0-18, `--diagnose --latency --breakdown --culprit`. Other
workers ran workloads at the same time, so timings are noisy. Four neighbour
runs each gave exactly one finding:

| run | p99 before → after | `breakdown_p99_us` queued / wait_cpu | `gain_pct` | grade |
| --- | ------------------ | ------------------------------------ | ---------- | ----- |
| 1 | 3,335.8 → 244.3 µs | 244.3 / 3,090.7 | 92.7 | `high` |
| 2 | 547.9 → 263.8 µs | 263.9 / 283.4 | 51.8 | `high` |
| 3 | 375.9 → 246.8 µs | 246.9 / 128.2 | 34.3 | `medium` |
| 4 | 3,546.5 → 223.1 µs | 223.2 / 3,322.6 | 93.7 | `high` |

Example line (run 1, evidence shortened):

```json
{"event":"finding","finding":"cpu_contention","target_pid":734982,"cpu":19,
 "culprit":{"comm":"sh","pid":734851,"pids":[734851]},"evidence":{...,"explained_pct":92.7,...},
 "fix":"taskset -a -cp 0-18 734851","expected_p99_us":{"before":3335.821,"after":244.277},
 "impact":{"gain_us":3091.5,"gain_pct":92.7,"grade":"high"},"confidence":"estimate"}
```

The same setup without the loops gave no finding, so the clean run stays
clean. The thresholds match what was recorded. The runs where the wait was
the tail (DI4 above: 96.4 % and 88.2 %, runs 1, 2 and 4 here) are `high`. The
ones where the p99 messages were mostly `queued`, which D's first-order model
does not remove (run 3, and the older recorded runs of 40.9 % in
`results/scenarios/diagnose-neighbour-market-data-unix.json` and 34.8 % in DI4
above, both from before DI1), are `medium`. So the grade says how much of the
tail this one fix explains. It does not say how bad the neighbour is. The TUI
(#61) shows the grade as a badge (`HIGH −93% p99` for run 1).

## Quota and noisy neighbour at once (DI9, #57)

`scenarios/run.sh quota+neighbour` starts the consumer in a `systemd-run
--scope` with `CPUQuota=1%`, pinned with `taskset -c $CPU`, next to two busy
loops pinned to the same CPU (`stress-ng --cpu 2` when it is installed, two
`sh -c 'while :; do :; done'` otherwise; `neighbour` uses the same fallback).
`OUT_DIR` sends the output elsewhere while testing.

**Coverage does not drop as the plan assumed.** The plan expected the mix to
fall between the two rules (24-50 % covered). On real runs it is ~1.0: while
the consumer's scope is throttled the busy loops run on that CPU, and A3
credits them with the whole throttled period. With rule 2 alone, the throttled
runs got one `cpu_contention` for `sh` and no quota finding, so the agent
would move the loops and still wait ~99 ms. So the rule uses the size of each
wait, not coverage: with a 1 % quota of a 100 ms period, CFS throttling holds a
message for ~99 ms, while the two busy loops alone delayed it 0.08-1.4 ms in
these runs. The cut is half of (period − quota), 49.5 ms here.

Runs: market-data/unix on CPU 17, `FLAGS="--culprit --diagnose --sched"`,
concurrent with other agents' workloads on the 20-CPU machine. The 1 % quota
throttles only sometimes (the market-data consumer rarely uses 1 ms of CPU in a
100 ms period):

| Scenario | Tries | Throttled | Throttled runs: coverage, avg `wait_cpu` | Findings |
| --- | ---: | ---: | --- | --- |
| quota+neighbour, old D | 6 | 2 | 0.97-0.98, 97-98 ms | `cpu_contention` (`sh`) only |
| quota+neighbour, DI9 | 24 | 3 | 0.93-1.00, 97.5-98.4 ms | `cpu_quota_throttling` only (`wait_share_pct` 100.0) |
| quota+neighbour, `QUOTA=5%` | 5 | 0 | – | `cpu_contention` (`sh`) |
| neighbour, DI9 | 1 | – | 1.00, 0.45 ms | `cpu_contention` (`sh`), as before |
| quota, DI9 | 6 | 4 | 0.01-0.03, 10-99 ms | `cpu_quota_throttling`, as before |

So at 1 % it throttled in 5 of 30 tries in all. Unthrottled quota+neighbour
runs are plain neighbour runs and get the `cpu_contention` finding alone. In
each throttled DI9 run, 99 of 100 messages waited past the cut. In the recorded
one, `sh` was the top culprit of the one other message (0.48 ms of 9.7 s of
wait), far under 20 %, so the quota is the only finding: lifting it takes the
p99 from 98.7 ms to 0.34 ms, while moving the loops would leave it.
Both findings appear together when the neighbour also delays the unthrottled
messages by ≥ 20 % of the wait; `observer/diagnose_test.c` checks that case (a
50 % quota: quota 60 %, `sh` 40 %, each with its own `after`) and the low-coverage
one (quota 60 %, `sh` 35 %). The real runs never produced it: at 1 % nearly
every message is throttled, at 5 % none was. `cpu_stat` was never present in
these launch-mode runs: the scope was gone by the end of the run.

Recorded in `results/scenarios/quota-neighbour-market-data-unix.json` (the
throttled run):

```json
{"event":"finding","finding":"cpu_quota_throttling","target_pid":778894,"cpu":17,"culprit":null,
 "cgroup":{"path":"/user.slice/user-1000.slice/user@1000.service/app.slice/run-p778894-i796095.scope","cpu_max":"1000 100000"},
 "evidence":{"messages":100,"messages_affected":100,"avg_wait_cpu_us":97466.071,
             "wait_cpu_share_pct":99.8,"culprit_attributed_pct":96.9,"wait_share_pct":100.0,
             "sched":{"cpu_percent":2.1,"voluntary":16,"involuntary":10,"migrations":10,"quota_pct":1.0},
             "breakdown_p99_us":{"queued":338.5,"wait_cpu":98393.1,"kernel":1.0},"explained_pct":99.7,
             "observer":{"ns_per_message":53602.8,"share_of_latency_pct":0.055}},
 "fix":"echo 'max 100000' > /sys/fs/cgroup/user.slice/user-1000.slice/user@1000.service/app.slice/run-p778894-i796095.scope/cpu.max",
 "expected_p99_us":{"before":98731.904,"after":340.733},
 "impact":{"gain_us":98391.2,"gain_pct":99.7,"grade":"high"},"confidence":"estimate"}
```

`culprit_attributed_pct` is 96.9, but the finding is the quota, not `sh`.
Without the rule, µblame blamed the neighbour, whose removal would not fix the
wait.

A quota-only run changes in one way: a throttled message now loses its whole
`wait_cpu` in the quota's `after`, not only the part no culprit covers (the unit
case: 21,000 → 1,000 µs). The set of findings is unchanged.

## What it shows

- **It names the slow syscall by itself (DI7).** In io-intensive, µblame now
  states the report's Q3 answer: 99.6 % of the latency is queued because the
  consumer `fsync`s once per message, at least ~0.95 ms each. market-data's
  queue, with only fast `recvfrom` calls, is left alone. The cure is a code
  change, so the fix is advice and the agent refuses to run it.
- **One line per cause, with its proof.** The noisy-neighbour run produces a
  single finding. It names the exact pid that was started as the neighbour and
  includes a command that moves it. A clean run produces nothing. In the DI11
  rerun, all 18 real runs got the expected answer, including 2 quota runs that
  were not throttled and rightly got no finding.
- **It reads like a report.** The head example is one line: 97.8 % of the
  latency was waiting for a CPU, `sh` ran for all of it, moving `sh` takes the
  p99 from 3.54 ms to 136 µs (`high`, 96.1 %), and µblame itself cost 0.13 % of
  the latency it measured.
- **Coverage tells contention from throttling.** Both look identical in A2's
  breakdown: `wait_cpu` goes up and `kernel` stays flat. A3 always finds
  *someone* on the core. The share of the wait those tasks actually covered
  (100 % vs 1-24 %) decides between "move this task" and "lift this quota". The
  cgroup's `cpu.max` confirms it.
- **Every finding carries its estimate, and it is labelled.**
  `expected_p99_us.after` is the same counterfactual as fix ranking (B), computed
  by D per finding: 297 → 145 µs for the neighbour, 99 → 8 ms for the quota
  (DI2). `confidence` stays `estimate` until the loop (G) re-runs and measures it.
- **It says how much of the tail it explains.** `breakdown_p99_us` shows the
  slowest messages were 98.5 % waiting for a CPU, and `explained_pct` says the
  fix accounts for 34.8 % of the p99, so the remaining 65 % is visibly left over
  instead of implied away.

## Limits

- Findings are per run, not per Interval. A `-p` attach that runs for a long time
  reports at Ctrl-C. At most 4 M messages are kept; the rest are counted on stderr.
- CPU causes (A2's `wait_cpu`) and a slow consumer (`queued` behind a slow
  syscall, DI7) are diagnosed. `kernel` time has no finding yet. A consumer
  that is slow in plain CPU work (no slow syscall) gets no `slow_consumer`
  finding.
- A quota on a cgroup v1 hierarchy is not read (v2 only).
- DI9's throttle cut is half of (period − quota). With a quota close to one
  CPU it gets small (5 ms at 90 %; the recorded stress-ng neighbour averaged
  5.8 ms), so heavy contention under a high quota would be called
  throttling. A quota of one CPU or more turns the rule off.
- A culprit group lists at most 16 pids; more pids of one comm are summed but
  not named (nor moved by the fix). Grouping is by comm only, not by cgroup or
  parent: two unrelated processes with one name form one group.
- `taskset` moves the culprit off the CPU. If the culprit is pinned on purpose
  (or is the producer), isolating the consumer's CPU is the other way to apply
  the same fix.

# C: Own cost of the observer

## What it does

With `--cost` (the µblame CLI flag, #47), every Sample says how much CPU time the
observer's own BPF programs used in that Interval, in total and per program. The
keys are appended after the required keys and after A1/A2's message keys:

| Key | Meaning |
| --- | ------- |
| `bpf_run_time_ns` | Total run time of all the observer's BPF programs in the Interval (ns). |
| `bpf_run_cnt` | Total number of times they ran in the Interval. |
| `bpf_ns_per_syscall` | `bpf_run_time_ns / syscall_count`: the whole cost spread over the Target's syscalls. Only printed when `syscall_count > 0`. |
| `bpf_ns_per_message` | `bpf_run_time_ns / messages` (A1). Only printed when the Interval has messages. |
| `bpf_progs` | `{"<object>.<program>": {"run_time_ns": ..., "run_cnt": ...}}` per program, so the expensive one stands out. |

A benchmark script, `docs/scripts/overhead-bench.sh`, measures the other side of
the cost: how much slower the workload runs when it is observed.

## How it works

- `observer/cost.c` calls `bpf_enable_stats(BPF_STATS_RUN_TIME)` once and keeps
  the returned fd open: the kernel only counts run time while some process holds
  such an fd.
- After loading, it registers every program of both BPF objects (`observer_bpf`
  and A1's `blame_bpf`, through a small `blame_object()` accessor) and, at the end
  of every Interval, reads `run_time_ns` and `run_cnt` with
  `bpf_prog_get_info_by_fd()` and prints the difference since the previous
  Interval. No `/proc`.
- Single enable point: `--cost` (`opts.cost` in `main.c`). Without it nothing is
  enabled and the Sample is byte-identical to the required one. If
  `bpf_enable_stats` fails (old kernel, no `CAP_SYS_ADMIN`), the observer prints a
  warning and leaves the cost keys out.
- `bpf_ns_per_message` needs A1's message count, so it appears with
  `--latency`/`--breakdown`; `bpf_progs` then also lists A1/A2's programs.

## What to keep in mind when reading the numbers

- **The programs run system-wide.** The `raw_syscalls` tracepoints and A2's
  `sched_*` programs fire for every syscall and every context switch on the machine
  and filter by tgid inside BPF. So `bpf_run_cnt` is much larger than the Target's
  `syscall_count`, and `bpf_ns_per_syscall` is the **whole** cost the observer adds
  to the machine, charged to the Target's syscalls, not the cost of one probe.
- `run_time_ns` is the time spent inside the BPF programs. The tracepoint dispatch
  around them is not included, and turning the stats on adds two clock reads per
  program run.
- The benchmark measures "with" from the observer's `Watching PID` line (the Target
  is resumed at that moment) to its exit, so the BPF load and verification time
  (A2's programs are large) is reported apart, as "startup".

## How it was checked

Local machine: VMware VM, kernel 7.0.0-1007-vmware, launch mode, observer as root
through `sudo -n`, flags `--breakdown --cost` (every feature built so far).

1. `bazel build //...`, `bazel test //...`, `docs/scripts/smoke-test.sh`,
   `clang-format` and `shellcheck` pass.
2. **Samples show nonzero run time** on both workloads (below), and every program
   of both objects reports its own run time and count.
3. **Every line is valid JSON.** The io-intensive run first showed broken Samples:
   A1's `blame_print_keys()` drained the ring buffer *inside* the Sample line, so a
   burst of message events landed in the middle of it (an existing bug, visible
   with `--breakdown`, not with `--cost`). Fixed: `main.c` drains the events just
   before the Sample, and `blame_print_keys()` no longer drains. After the fix, 0
   invalid lines in a 10,000-message io-intensive run.
4. **Benchmark**: `docs/scripts/overhead-bench.sh`, 5 runs each.

## Example of output

market-data, unix socket, 100 messages, one Sample (after the required and A1/A2
keys):

```json
"bpf_run_time_ns":167607,"bpf_run_cnt":1361,"bpf_ns_per_syscall":1205.8,"bpf_ns_per_message":1676.1,
"bpf_progs":{"observer_bpf.on_sys_enter":{"run_time_ns":24299,"run_cnt":308},
 "observer_bpf.on_sys_exit":{"run_time_ns":23779,"run_cnt":307},
 "observer_bpf.on_thread_exit":{"run_time_ns":301,"run_cnt":2},
 "blame_bpf.blame_sys_enter":{"run_time_ns":18114,"run_cnt":308},
 "blame_bpf.blame_sys_exit":{"run_time_ns":78672,"run_cnt":307},
 "blame_bpf.blame_wakeup":{"run_time_ns":11049,"run_cnt":43},
 "blame_bpf.blame_wakeup_new":{"run_time_ns":0,"run_cnt":0},
 "blame_bpf.blame_switch":{"run_time_ns":10913,"run_cnt":84},
 "blame_bpf.blame_thread_exit":{"run_time_ns":480,"run_cnt":2}}
```

io-intensive, unix socket, a typical Sample (1 s, 900 messages):

```json
"syscall_count":2705,"messages":900,"message_latency_us":{"p50":186477.316,...},
"bpf_run_time_ns":40583058,"bpf_run_cnt":299084,"bpf_ns_per_syscall":15003.0,"bpf_ns_per_message":45092.3,
"bpf_progs":{"observer_bpf.on_sys_enter":{"run_time_ns":4068256,"run_cnt":60149}, ...
 "blame_bpf.blame_sys_exit":{"run_time_ns":14917212,"run_cnt":60148},
 "blame_bpf.blame_wakeup":{"run_time_ns":5764803,"run_cnt":19835},
 "blame_bpf.blame_switch":{"run_time_ns":7585357,"run_cnt":38651}, ...}
```

Whole io-intensive run (12 Samples): 456 ms of BPF time over 4.36 M program runs
(105 ns per run), 10,000 messages, 30,107 Target syscalls.

## Benchmark

`docs/scripts/overhead-bench.sh`, 5 runs each, unix-socket consumer, observer flags
`--breakdown --cost`, wall time in ms:

| workload | without (mean ± sd) | with (mean ± sd) | overhead (mean) | median without / with | overhead (median) | observer startup |
| --- | --- | --- | --- | --- | --- | --- |
| io-intensive | 10997.8 ± 102.4 | 11754.9 ± 1167.0 | +6.9 % | 10946.8 / 11253.0 | +2.8 % | 38.5 ± 2.2 |
| market-data | 4.3 ± 0.5 | 4.6 ± 0.3 | +7.0 % | 4.3 / 4.6 | +7.0 % | 40.8 ± 2.5 |

- io-intensive: the median says +2.8 %. The mean (+6.9 %) is pulled up by one "with"
  run of 13.8 s; other agents were building and running workloads on the same
  machine. Earlier series on this machine had one ~20 s run in either column, so a
  single slow run is machine noise, not the observer.
- market-data: 100 messages in ~4 ms; +0.3 ms with the observer is in line with
  ~1.2 µs of BPF time per syscall over ~140 syscalls plus the context switches.
- Startup (load + verify + attach of both objects) is ~40 ms, paid once.
- The unix-socket workloads all use `/tmp/producer_consumer.sock`, so a run by
  someone else on the machine can steal the connection. The script waits until no
  other `*-unix-producer` is running and stops a producer left waiting after 5 s.

## What it shows (for REPORT.md)

- **Per message:** 1.7 µs of BPF time on market-data (p50 latency 53 µs, so ~3 % of
  the measured latency) and 45 µs on io-intensive (p50 latency ~190 ms, 0.02 %).
- **Per program run:** ~105 ns. The cost per *message* is high on io-intensive
  because the programs run for the whole machine: ~60,000 `raw_syscalls` hits and
  ~58,000 scheduler events per second, against the Target's ~2,700 syscalls. Most
  of the time is A1's `blame_sys_exit` (packet decode) and A2's `sched_*` programs.
- **End to end:** +2.8 % median wall time on io-intensive, +0.3 ms on a 4 ms
  market-data run, plus ~40 ms one-off startup.
- Cheapest way to reduce it (out of scope here): filter by tgid before doing any
  work, or attach to the Target's syscalls only.

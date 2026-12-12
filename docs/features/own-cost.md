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

1. `bazel build //...`, `bazel test //...`, `clang-format` and `shellcheck` (the CI
   checks) pass locally.
2. **Root runs.** The hackathon sudoers rule on this machine covers only another
   worktree's Bazel output path, so `sudo -n` is refused for this worktree's
   observer, and, per the workflow, it was not worked around. The Samples below
   therefore come from CI: the smoke job runs `observer -- md-unix-consumer` as
   root on a GitHub runner and prints its stdout in the job log
   (`gh run view <id> --log | grep bpf_run_time_ns`).
3. **Benchmark.** `docs/scripts/overhead-bench.sh` (5 runs each; the observer runs
   with `--breakdown --cost`, every feature built so far, override with `FLAGS=`).
   Without root it runs only the "without" half and says so.

## Example of output

From the CI smoke job (market-data, unix socket, 100 messages), Sample keys after
the required and A1/A2 ones:

```json
(added from the CI smoke log after the first push)
```

## Benchmark

Local machine (VMware VM, kernel 7.0.0-1007-vmware), unix-socket consumer,
5 runs each, mean ± stddev of wall time in ms:

| workload | without observer | with observer | overhead | observer startup |
| --- | --- | --- | --- | --- |
| io-intensive | 12905.2 ± 4150.4 | not measured here (no `sudo -n`) | | |
| market-data | 3.9 ± 0.1 | not measured here (no `sudo -n`) | | |

The io-intensive spread comes from the first run of each series (20.3 s, then
10.9-11.3 s): cold page cache for `updates.log`, and other agents' builds running on
the same machine. Without it the mean is 11.05 s. market-data's consumer handles
only 100 messages, so its wall time is a few ms and any observer cost there is
mostly per-syscall overhead on a very short run.

To fill the "with" column, run on a machine where the observer may run as root:

```bash
docs/scripts/overhead-bench.sh      # prints the table above, complete
```

## What it shows (for REPORT.md)

- ns per message and ns per syscall of the observer, per Interval, from the kernel's
  own accounting, and which program costs most (`bpf_progs`).
- Against the measured latency: `bpf_ns_per_message` / (`message_latency_us.p50` ×
  1000) is the share of a message's latency the observer could at most account
  for.
- The with/without table above is the end-to-end view of the same cost.

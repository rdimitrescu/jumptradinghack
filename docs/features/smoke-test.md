# T3: BPF smoke test (`docs/scripts/smoke-test.sh`)

## What it does

An end-to-end check that the observer's BPF programs pass the verifier on a
real kernel, attach to the `raw_syscalls` tracepoints and produce valid Samples.

```console
docs/scripts/smoke-test.sh
```

1. `bazel build` the observer and the market-data unix producer and consumer
   (this also regenerates `vmlinux.h` from the running kernel's BTF and the
   BPF skeleton).
2. Starts `md-unix-producer` first (it must be listening), like
   `./run.sh market-data unix consumer` does.
3. Runs the observer in launch mode: `observer -- md-unix-consumer`
   (see [launch-mode.md](launch-mode.md)), with a 60 s timeout.
4. Checks:
   - the observer exits 0;
   - stdout has at least one line;
   - every line is a JSON object;
   - every **Sample** line has integer `timestamp`, `pid`, `syscall_count`,
     `syscall_errors`, `unmatched_exits`, `start_failures` and
     `syscall_duration_histogram` as a list of 5 integers. Lines with an
     `"event"` key are per-message events added by A1
     ([message-latency.md](message-latency.md)); they only have to be valid JSON;
   - there is at least one Sample and the total `syscall_count` is > 0.
5. Repeats steps 2-4 with a fresh producer and `observer --latency --breakdown`:
   A1 per-message event lines are interleaved with the Samples, and an event
   printed in the middle of a Sample made both lines invalid JSON (#48), so
   every line must still parse.

It prints the observer's stderr and the first 40 lines of stdout, then `SMOKE TEST PASSED`, or
`SMOKE TEST FAILED: <reason>` and exits 1.

Root: as root the observer runs directly; otherwise it runs through `sudo -n`,
which never prompts. If `sudo -n` is refused, the script says so explicitly
(`'sudo -n <path>' was refused: passwordless sudo does not cover this path`).

No timing assertions (too noisy); the count-based regression gate is E (#13).

## Where it runs

| Where | How | Result |
| ----- | --- | ------ |
| GitHub Actions, `.github/workflows/smoke.yml`, `ubuntu-latest` | every push (any branch) and manual dispatch; installs `clang`, `libbpf-dev`, `linux-tools-$(uname -r)` (bpftool; falls back to the upstream static bpftool); runner user has passwordless `sudo` | **green**: kernel `7.0.0-1020-azure`, BTF present, BPF loads |
| Locally (a developer machine) | `sudo -n` via the hackathon sudoers rule | passes only where the rule covers that worktree's `bazel-bin/observer/observer` |

On the author's machine the run from this worktree (`t3-smoke-test`) could not
do the root step: the temporary sudoers rule covers the observer path of
another worktree's Bazel output base only, so `sudo -n` is refused
(`sudo: interactive authentication is required`) and the script fails with the
message above, as designed. Build and the output checks were exercised there;
the root part was verified on the CI runner instead.

## How it was checked

- CI run on the GitHub runner (kernel 7.0.0-1020-azure): exit 0, 1 Sample,
  139 syscalls (and, since A1, 100 message events).
- The JSON checker was run against a real file (`results-alex/cpu-intensive-net-consumer.json`:
  15 Samples, accepted) and against bad inputs, all rejected: empty output,
  `syscall_count` 0, a histogram of 4 buckets.
- Locally, the refused `sudo -n` path gives a clear failure and exit 1.
- A first CI run printed `SMOKE TEST PASSED` but exited 1: the `EXIT` trap's
  `kill`/`wait` on the already finished producer overrode the status. The trap
  now keeps the script's own status.
- After A1 landed, stdout also carries `{"event":"message",...}` lines; the
  first version required the Sample keys on every line and failed on them. The
  check now tells events from Samples. The real CI output (1 Sample + 100
  events) is accepted, an events-only output is rejected.

## Output (CI)

```text
== start producer
== observer -- md-unix-consumer
-- observer stderr:
   Watching PID 3404; Ctrl-C to stop.
   PID 3404 exited.
-- observer stdout:
   {"event":"message","ts_ns":47654330522,"tid":3404,"cpu":0,"symbol":"IBM","price":222,"latency_us":15.448}
   ... (100 event lines)
   {"timestamp":1797072031,"pid":3404,"syscall_count":139,"syscall_errors":2,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[135,3,1,0,0],"messages":100,...}
== check output
1 sample(s), 100 event line(s), total syscall_count = 139
SMOKE TEST PASSED
```

## What it shows

- The BPF object builds against a kernel other than the author's (vmlinux.h is
  generated from the runner's BTF), passes the verifier and attaches there:
  the observer is portable at least across 7.0 generic and azure kernels.
- On the runner the unix consumer makes **139** syscalls, the same count as on
  bare metal (launch-mode.md: 139, hist `[131,7,1,0,0]`), with the same 2
  loader `ENOENT` errors and 0 unmatched exits: the count is deterministic
  across machines, only the duration histogram moves.
- Every push now proves that the BPF side still loads and produces well-formed
  Samples, which unit tests (T2) cannot.
- #48: locally (kernel 7.0.0-44) both runs pass: 1 Sample, 139 syscalls; the
  `--latency --breakdown` run adds 100 event lines, all valid JSON.

# F99: Launch mode (`observer -- <cmd>`)

## What it does

The observer can start the **Target** itself instead of attaching to a running PID:

```console
sudo ./bazel-bin/observer/observer -- ./bazel-bin/market-data/md-shm-consumer
```

1. `fork()`; the child redirects stdout to `/dev/null` (the observer's stdout
   carries the JSON), drops back to the invoking user (`SUDO_UID`/`SUDO_GID`),
   sets `PR_SET_PDEATHSIG` and stops itself with `SIGSTOP` **before** `execvp()`.
2. The observer loads and attaches the BPF programs with `target_tgid` = child PID.
3. Only then it sends `SIGCONT`; the workload starts and every syscall is seen,
   starting with `execve`'s exit and the dynamic loader.
4. When the Target exits (`pidfd`), the last, partial **Interval** is emitted.

`run.sh` takes a 4th argument: `launch` (default) or `attach` (the old behaviour,
`observer <PID>`). In `launch` mode the observed role is started by the
observer; the producer still starts first, because the consumer connects to it.

## Why

market-data processes 100 updates and finishes in about 5 ms. In `attach` mode
the observer is started after the consumer and loading BPF takes much longer,
so the Target had already exited: all six `results/market-data-*.json` were empty
(`Cannot watch PID ...: No such process`).

## How it was measured

`./run.sh market-data <shm|unix|net> <consumer|producer>` on bare metal
(Ryzen 7 7735HS, 16 CPUs, kernel 7.0.0-44-generic), observer through the
`sudo -n` hackathon rule.

## Output

| market-data | attach (before) | launch: consumer | launch: producer |
| ----------- | --------------- | ---------------- | ---------------- |
| shm  | 0 samples | 40 syscalls, hist `[31,8,1,0,0]`  | 145 syscalls |
| unix | 0 samples | 139 syscalls, hist `[131,7,1,0,0]` | 249 syscalls |
| net  | 0 samples | 139 syscalls, hist `[112,24,3,0,0]` | 248 syscalls |

```json
{"timestamp":1797070687,"pid":1005214,"syscall_count":40,"syscall_errors":2,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[31,8,1,0,0]}
```

## What it shows

- For 100 messages, the shm consumer makes **40** syscalls and the socket
  consumers **139**: the difference of ~100 is one `recv` per message. The ~40
  common syscalls are process start-up (loader, `mmap`, opening files).
- The 2 errors per run are the dynamic loader probing library paths (`ENOENT`),
  visible only because the observer now sees the process from `execve`.
- `unmatched_exits` is 0: no syscall was in flight when observation began.

## Notes

- With launch mode as the default, numbers for the other workloads also change
  slightly (start-up syscalls appear, unmatched exits disappear). The final
  `results/` are re-collected once, after the feature freeze.
- The required Sample keys and their order are unchanged.

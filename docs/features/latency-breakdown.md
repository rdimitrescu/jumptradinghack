# A2: Latency breakdown (queued / waiting for CPU / kernel delivery)

## What it does

Every message event from A1 is split into three parts that add up exactly to
its latency:

```json
{"event":"message","symbol":"IBM","latency_us":3403.418,
 "queued_us":0.000,"wait_cpu_us":3371.780,"kernel_us":31.638}
```

| Part | Meaning |
| ---- | ------- |
| `queued_us` | The packet sat in the socket while the consumer was busy elsewhere (processing earlier messages, `fsync`, ...) and had not yet called this `recv`. |
| `wait_cpu_us` | The consumer was **runnable but not running**: woken (or preempted) and waiting for a CPU. |
| `kernel_us` | The rest: delivery through the socket, the wakeup and the syscall path. |

Each Sample gets the per-Interval averages:

```json
"breakdown_avg_us":{"queued":792.256,"wait_cpu":2965.839,"kernel":6.172},"breakdown_truncated":0
```

## How it works

In `observer/blame.bpf.c`, next to A1:

- **Runnable intervals per consumer thread.** A thread becomes runnable at
  `sched_wakeup` / `sched_wakeup_new`, or at `sched_switch` when it is preempted
  while still `TASK_RUNNING`; it stops being runnable when `sched_switch` puts it on
  a CPU. The last 64 intervals per thread are kept in a ring (`runq_hist`).
  Attached as `tp_btf` programs to read `task_struct->tgid` with CO-RE.
- **Per message,** with `ts` = producer timestamp, `enter` = when the consumer
  entered the read that returned the packet, `now` = when it returned:
  - `wait_cpu` = runnable time of the consumer thread inside `[ts, now]`;
  - `queued` = `[ts, enter]` minus the runnable time inside it (0 if the consumer was
    already waiting in `recv` when the message was sent);
  - `kernel` = `latency - wait_cpu - queued`.
- The overlap is summed with `bpf_loop`, and the packet decoder is a global BPF
  function, so the verifier checks it once rather than for each of the 64 `readv`
  slots (without this, the program hit the verifier's size limit, `E2BIG`).

## Limits

- With only the last 64 runnable intervals per thread, a message older than that
  history gets `wait_cpu` as a **lower bound** and the event carries
  `"wait_cpu_lower_bound":true` (counted in `breakdown_truncated`). This happens in
  io-intensive, where messages wait seconds in the socket; their latency is then
  almost entirely `queued` anyway.
- Same coverage as A1: socket variants only (no syscall to hook in shm).

## How it was measured

Bare metal, Ryzen 7 7735HS (16 CPUs), kernel 7.0.0-44-generic, launch mode, `sudo -n`.

1. **Clean:** `./run.sh market-data unix consumer`.
2. **Noisy neighbour:** two busy loops pinned to CPU 3
   (`taskset -c 3 sh -c 'while :; do :; done'`, twice) and the consumer launched as
   `observer -- taskset -c 3 md-unix-consumer`.
3. `./run.sh io-intensive net consumer`.

In all runs, `queued + wait_cpu + kernel == latency` for every message (0 mismatches).

## Output and what it shows

**market-data/unix, 100 messages**

| | clean | noisy neighbour on the consumer's CPU |
| --- | --- | --- |
| latency p50 | 316 µs | **3,750 µs** (×12) |
| avg `wait_cpu` | 0.12 µs | **2,966 µs** |
| avg `queued` | 324 µs | 792 µs |
| avg `kernel` | 4.9 µs | 6.2 µs |

The tool says *why* the latency went up: the consumer was waiting for a CPU, not
the kernel being slower. The first message of the clean run shows the opposite case:
the consumer was already blocked in `recv`, so `queued = 0`, `wait_cpu = 6.8 µs`
(wakeup to running) and `kernel = 31.8 µs`.

**io-intensive/net, 9,998 messages:** latency grows to ~5 s and is >99.9 % `queued`;
`wait_cpu` stays around 0.4 ms and `kernel` around 5 µs. The consumer is the
bottleneck (one `fsync` per message), not the CPU and not the network stack.

This is the input for A3 (who held the CPU during `wait_cpu`) and B (fix ranking).

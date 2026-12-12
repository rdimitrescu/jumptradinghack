# REPORT (DRAFT placeholder)

> **DRAFT.** This is a working draft, not the submitted report. The real
> `REPORT.md` at the repo root is written by the team. Tables are filled
> from `results/*.json` after `docs/scripts/collect-results.sh` runs;
> bullets are hypotheses to confirm or reject against those numbers.

## Environment

| Item | Value |
| ---- | ----- |
| Kernel | 7.0.0-1007-vmware |
| CPUs | 20 |
| Virtualization | VMware guest (not the course VM) |
| libbpf | 1.6.3 |
| Bazel | 9.3.3 (via Bazelisk) |

## Workload wall-clock times (measured without the observer, no root)

One producer/consumer pair per **Run**, consumer timed from its start to exit.

| Workload | shm | unix | net |
| -------- | --- | ---- | --- |
| market-data | ~5 ms | ~5 ms | ~6 ms |
| cpu-intensive | ~68 s (from the observed run; not hung, both at 100 % CPU) | ~16.5 s | ~8.9 s |
| io-intensive | ~11.1 s | ~11.0 s | ~11.1 s |

Note: cpu-intensive/shm is not comparable one-to-one with the socket variants:
it is built with `MAX_VALUES_PRODUCED 50000` and `COLLATZ_BATCH 5000`, against
`10000` and `3000` for `unix` and `net`, so about 8x more Collatz work.

## Known limitation: market-data is too short to observe

market-data reads 100 updates and exits in about 5 ms. `run.sh` starts the
**Observer** only after the consumer is running, and loading the BPF programs
takes far longer than 5 ms, so the **Target** has exited before the
Observer attaches. Confirmed: all six market-data result files are empty
(`Cannot watch PID ...: No such process`).

Fixed by **launch mode** (`observer -- <cmd>`, commit `24a215a`, issue #4;
see `docs/features/launch-mode.md`): the Observer starts the Target, attaches,
then lets it run, so it sees the very first syscall without changing any
workload. `run.sh` now uses it by default.

## Results

Totals are sums over all **Samples** of a **Run** (collected 2026-12-12 with
`docs/scripts/collect-results.sh`). market-data has no data: see the
known limitation above.

### Consumer

| Workload | IPC | samples | syscalls | errors | unmatched | <10us | <100us | <1ms | <10ms | >=10ms |
| -------- | --- | ------- | -------- | ------ | --------- | ----- | ------ | ---- | ----- | ------ |
| market-data | shm | 0 samples | | | | | | | | |
| market-data | unix | 0 samples | | | | | | | | |
| market-data | net | 0 samples | | | | | | | | |
| cpu-intensive | shm | 68 | 8 | 1 | 0 | 6 | 1 | 1 | 0 | 0 |
| cpu-intensive | unix | 17 | 15 | 1 | 1 | 6 | 9 | 0 | 0 | 0 |
| cpu-intensive | net | 9 | 9990 | 1 | 0 | 9986 | 4 | 0 | 0 | 0 |
| io-intensive | shm | 12 | 30013 | 0 | 1 | 13895 | 6116 | 1005 | 8997 | 0 |
| io-intensive | unix | 11 | 30043 | 0 | 1 | 13924 | 6125 | 1356 | 8638 | 0 |
| io-intensive | net | 11 | 30046 | 0 | 0 | 14121 | 5930 | 1116 | 8879 | 0 |

### Producer

| Workload | IPC | samples | syscalls | errors | unmatched | <10us | <100us | <1ms | <10ms | >=10ms |
| -------- | --- | ------- | -------- | ------ | --------- | ----- | ------ | ---- | ----- | ------ |
| market-data | shm | 0 samples | | | | | | | | |
| market-data | unix | 0 samples | | | | | | | | |
| market-data | net | 0 samples | | | | | | | | |
| cpu-intensive | shm | 68 | 7 | 1 | 0 | 5 | 2 | 0 | 0 | 0 |
| cpu-intensive | unix | 8 | 15 | 0 | 0 | 4 | 11 | 0 | 0 | 0 |
| cpu-intensive | net | 8 | 9986 | 0 | 0 | 9985 | 1 | 0 | 0 | 0 |
| io-intensive | shm | 11 | 19883 | 6 | 0 | 9941 | 49 | 744 | 9149 | 0 |
| io-intensive | unix | 11 | 9814 | 0 | 1 | 9747 | 21 | 0 | 0 | 46 |
| io-intensive | net | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

## Q1. Which IPC mechanism makes the most system calls? Why?

- DRAFT: per message, sockets cost syscalls and `shm` does not, unless a
  thread has to sleep. cpu-intensive: `net` consumer 9990 syscalls for 10000
  values (one `recv` each), `shm` consumer **8** syscalls in 68 s for 50000
  values.
- DRAFT: the count depends on how the code uses the mechanism, not only on the
  mechanism. cpu-intensive/`unix` makes only 15 syscalls because it sends all
  10000 values with a few `writev`/`readv` calls (`IOV_BATCH_LIMIT` 1024),
  while `net` sends one value per `send`. Same data, ~660x fewer syscalls.
- DRAFT: in io-intensive all three consumers make ~30000 syscalls (3 per
  update). The sockets do `recv` + `write` + `fsync`; `shm` replaces `recv`
  with a `futex` (condition-variable wait/wake). The per-update `write` and
  `fsync` to `updates.log` dominate, so the IPC choice barely changes the
  total.
- DRAFT: io-intensive producers differ: `shm` ~19900 (~2 `futex` per message:
  waking the consumer and sleeping on a full 100-slot buffer), `unix` ~9800
  (one `send` each), `net` 0 observed. Hypothesis for `net`: loopback TCP
  buffers absorb all 10000 small messages, so the producer finished before
  the Observer attached (one all-zero **Final Sample**); `unix` stream sockets
  account each small send with much more buffer overhead, so the producer
  blocks (46 calls `>=10ms`) and is paced by the consumer.

## Q2. Why does the `shm` variant behave differently from the socket ones?

- DRAFT: data moves through mapped memory with no kernel crossing. Only
  synchronization can enter the kernel, and only when a thread must sleep or
  wake another (`futex`).
- DRAFT: cpu-intensive/`shm` never sleeps: the consumer busy-polls
  `produced_count` under a mutex, so it burns 100 % CPU and makes no
  syscalls (8 in 68 s, all setup/teardown). Low syscall count does not mean
  idle.
- DRAFT: io-intensive/`shm` uses a process-shared mutex + condition variable,
  so it does block: the producer has ~9150 `futex` waits in the `<10ms`
  bucket, i.e. it waits on the consumer, which is limited by `fsync`.
- DRAFT (code observation): cpu-intensive/`shm` initialises its mutex without
  `PTHREAD_PROCESS_SHARED` although two processes share it (io-intensive does
  set it). It worked here, but it is not guaranteed to.
- DRAFT: cpu-intensive/`shm` is built with ~8x more work (50000 values x
  5000 batch vs 10000 x 3000), so its 68 s is not comparable with the
  sockets' 9-17 s.

## Q3. How does the histogram change between cpu-intensive and io-intensive?

- DRAFT: cpu-intensive: almost everything in `<10us` (`net` consumer: 9986 of
  9990). The time goes to Collatz in user space; each syscall is a quick
  non-blocking `recv`.
- DRAFT: io-intensive consumers: roughly 46 % `<10us`, 20 % `<100us`, 4 %
  `<1ms`, **29 % in `<10ms`**, and that `<10ms` share is the same (~8600-9000)
  for `shm`, `unix` and `net`. The only call common to all three and made once
  per update is `fsync`, so the `<10ms` bucket is the `fsync`s waiting for the
  disk (strace's per-call time for `fsync` is CPU time, not wall-clock time).
- DRAFT: cpu-intensive/`unix` hides its long wait: the consumer sits ~8 s
  in one `readv` waiting for the whole batch. That call started before the
  Observer attached, so it shows up as one **Unmatched Exit** and not as a
  `>=10ms` entry, and the first **Samples** are all zeros. It also explains
  why `unix` takes longer than `net` (17 vs 9 s): the batch serializes
  produce-then-consume, while per-value `send` pipelines them.
- DRAFT: a few isolated **Syscall Errors** (1 each in some cpu-intensive runs,
  6 in io-intensive/`shm` producer, plausibly `futex` returning `EAGAIN`) are
  not identifiable without a per-syscall breakdown.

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
| cpu-intensive | >65 s (killed; not hung, both at 100 % CPU) | ~16.5 s | ~8.9 s |
| io-intensive | ~11.1 s | ~11.0 s | ~11.1 s |

Note: cpu-intensive/shm is not comparable one-to-one with the socket variants:
it is built with `MAX_VALUES_PRODUCED 50000` and `COLLATZ_BATCH 5000`, against
`10000` and `3000` for `unix` and `net`, so about 8x more Collatz work.

## Known limitation: market-data is too short to observe

market-data reads 100 updates and exits in about 5 ms. `run.sh` starts the
**Observer** only after the consumer is running, and loading the BPF programs
takes far longer than 5 ms, so the **Target** has normally exited before the
Observer attaches: expect empty (or all-zero) result files for every
market-data **Run**, both **Roles**.

The rules forbid modifying workloads but allow adding new ones. Options for
the team (not done, out of the agreed scope):

- add a test workload that feeds market-data a much longer input, or
- add a variant that replays `updates__10k.txt` in a loop.

## Results (filled after `collect-results.sh`)

Totals are sums over all **Samples** of a **Run**.

### Consumer

| Workload | IPC | syscalls | errors | unmatched | <10us | <100us | <1ms | <10ms | >=10ms |
| -------- | --- | -------- | ------ | --------- | ----- | ------ | ---- | ----- | ------ |
| market-data | shm | | | | | | | | |
| market-data | unix | | | | | | | | |
| market-data | net | | | | | | | | |
| cpu-intensive | shm | | | | | | | | |
| cpu-intensive | unix | | | | | | | | |
| cpu-intensive | net | | | | | | | | |
| io-intensive | shm | | | | | | | | |
| io-intensive | unix | | | | | | | | |
| io-intensive | net | | | | | | | | |

### Producer

| Workload | IPC | syscalls | errors | unmatched | <10us | <100us | <1ms | <10ms | >=10ms |
| -------- | --- | -------- | ------ | --------- | ----- | ------ | ---- | ----- | ------ |
| market-data | shm | | | | | | | | |
| market-data | unix | | | | | | | | |
| market-data | net | | | | | | | | |
| cpu-intensive | shm | | | | | | | | |
| cpu-intensive | unix | | | | | | | | |
| cpu-intensive | net | | | | | | | | |
| io-intensive | shm | | | | | | | | |
| io-intensive | unix | | | | | | | | |
| io-intensive | net | | | | | | | | |

## Q1. Which IPC mechanism makes the most system calls? Why?

- DRAFT: sockets (`unix`, `net`) should dominate: every message costs at
  least one `send`/`recv` (or `read`/`write`) pair.
- DRAFT: `net` may make slightly more than `unix` if partial reads force
  extra `recv` calls; check the counts.
- DRAFT: `shm` should be near zero in steady state: the data moves through
  mapped memory, and only setup (`shm_open`, `mmap`) and teardown are syscalls.

## Q2. Why does the `shm` variant behave differently from the socket ones?

- DRAFT: no kernel crossing per message. Synchronization in cpu-intensive/shm
  is a `pthread_mutex` in shared memory, which only enters the kernel
  (`futex`) under contention.
- DRAFT: the consumer busy-polls the shared counter, so it burns CPU instead
  of blocking: low syscall count, but 100 % CPU even when idle.
- DRAFT (code observation): the mutex is created with default (process-private)
  attributes even though two processes share it; worth a sentence on why
  that is fragile.

## Q3. How does the histogram change between cpu-intensive and io-intensive?

- DRAFT: cpu-intensive should be few syscalls, mostly `<10us`; the time goes
  to computation in user space, not into the kernel.
- DRAFT: io-intensive should be many more syscalls, with more weight in the
  slower buckets (`<100us`, `<1ms`) from writes to `updates.log` and from
  blocking reads that wait for the producer.
- DRAFT: a blocking `recv` counts its whole wait as syscall duration, so long
  buckets mean waiting for data, not a slow kernel.

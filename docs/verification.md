# Verification: observer vs. strace

Status: **passed** (run on 2026-12-12). The BPF verifier accepted the
programs, and the **Observer** counted every syscall strace counted.

## Method

- **Run:** io-intensive / `unix`, consumer **Role** (about 11 s long).
  market-data was the first choice but finishes in about 5 ms, before either
  tool can attach.
- The **Observer** attaches first. `strace -c -f -p <consumer>` attaches only
  after the Observer prints `Watching PID`, so every syscall strace sees, the
  Observer also sees.
- Both tools detach when the **Target** exits, the Observer after printing its
  **Final Sample**.
- Raw output goes to `docs/verification/` (`observer.json`, `observer.log`,
  `strace.txt`).

## What to compare

- strace total `calls` against the Observer's `syscall_count + unmatched_exits`
  summed over all **Samples**. When strace attaches it interrupts an in-flight
  syscall, which the Observer then sees as an **Unmatched Exit**.
- Expectation: the Observer count is a little higher than strace's, because
  the Observer attached earlier. Any shortfall is a bug.
- Errors: strace's `errors` column against the Observer's `syscall_errors`.

## Results

| Tool | syscalls | unmatched exits | errors |
| ---- | -------- | --------------- | ------ |
| Observer | 30052 | 1 | 0 |
| strace | 29776 | n/a | 0 |

- The Observer counted 276 more syscalls than strace (+0.9 %). At about 2600
  syscalls per second, that is roughly 0.1 s of activity: the gap between the
  Observer attaching and strace attaching. This matches the expectation that
  the Observer is never lower.
- The single **Unmatched Exit** falls in the first **Sample**: the consumer
  was already inside a syscall (most likely a blocking `recvfrom`) when the
  Observer attached.
- 12 **Samples**: 11 full **Intervals** plus the **Final Sample**, which is
  smaller (1464 syscalls) because it covers only part of a second.
- strace's breakdown (`fsync` 9903, `write` 9968, `recvfrom` 9903, `close` 2)
  shows the io-intensive consumer does one `recvfrom` + `write` + `fsync` per
  update. In the Observer's histogram about 700 calls per second (roughly 30 %)
  sit in the `<10ms` bucket and most of the rest are `<10us`. The slow ones are
  most likely the `fsync`s: the collected results show the same ~9000 slow
  calls for the `shm`, `unix` and `net` consumers, and `fsync` is the only
  once-per-update call they all share (see `REPORT.md`, Q3).
  strace's `seconds` column is not comparable here: it is not wall-clock time.
- Preflight check (`sleep 2`): 2 syscalls + 1 unmatched exit. The unmatched
  exit is the sleep already in progress when the Observer attached; the 2
  syscalls are `sleep`'s cleanup before `exit_group` (which never returns, so
  it is not counted). The Observer stopped by itself when the **Target**
  exited.

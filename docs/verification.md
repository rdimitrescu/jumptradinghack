# Verification: observer vs. strace

Status: **pending**, waiting for a root run of `docs/scripts/verify-strace.sh`.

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
| Observer | | | |
| strace | | n/a | |

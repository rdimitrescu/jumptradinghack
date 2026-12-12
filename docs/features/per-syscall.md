# I01: Per-syscall breakdown (#17)

## What it does

With `--per-syscall` (also part of `--all`), every Sample gets a `per_syscall`
object: for each syscall name, the number of calls in the Interval, how many
returned an error, and the same 5-bucket duration histogram as the required
`syscall_duration_histogram` (`<10us, <100us, <1ms, <10ms, >=10ms`). It shows
the 10 syscalls with the most calls in the Interval (most first), plus every
other syscall that returned an error, so no error stays unexplained.

```json
"per_syscall":{"recvfrom":{"count":101,"errors":0,"hist":[99,2,0,0,0]}, ...,
               "ioctl":{"count":1,"errors":1,"hist":[1,0,0,0,0]},
               "access":{"count":1,"errors":1,"hist":[1,0,0,0,0]}}
```

The key is appended after the required keys (and after the other features'
keys). Without `--per-syscall` the module is not loaded and the Sample is
byte-identical to the required one.

## How it works

- `observer/persys.bpf.c` (own skeleton, `target_tgid` rodata): its own
  `raw_syscalls/sys_enter` / `sys_exit` pair, so the required programs in
  `observer.bpf.c` are untouched. Entry time per thread in a hash; at exit the
  syscall number comes from the tracepoint (`ctx->id`) and indexes a
  `PERCPU_ARRAY` of 512 `{count, errors, hist[5]}` entries. Buckets come from
  `bucket.h`, the same edges as the required histogram.
- `observer/persys.c` sums the per-CPU entries, takes the Interval delta, keeps
  the top 10 by count and prints names from `observer/sysnames.h`, a table
  generated from `<asm/unistd_64.h>` (all 385 x86_64 syscalls; anything else
  prints as `sys_<n>`).

## How it was measured

Bare metal, 16 CPUs, NVMe, kernel 7.0.0-44-generic, observer via `sudo -n`,
producer started first from the variant directory, consumer launched by the
observer (`--per-syscall -- <consumer>`).

**io-intensive / unix consumer**, a steady 1 s Interval:

| syscall | count | errors | <10us | <100us | <1ms | <10ms | >=10ms |
| ------- | ----: | -----: | ----: | -----: | ---: | ----: | -----: |
| write | 2,086 | 0 | 12 | 2,074 | 0 | 0 | 0 |
| recvfrom | 2,072 | 0 | 2,023 | 49 | 0 | 0 | 0 |
| fsync | 2,072 | 0 | 0 | 0 | 2,069 | 3 | 0 |
| clock_gettime | 2,072 | 0 | 2,062 | 10 | 0 | 0 | 0 |
| **required histogram** (8,302 calls) | | | 4,087 | 2,143 | 2,069 | 3 | 0 |

**market-data / unix consumer**, whole run (one Sample, 139 syscalls, 2 errors):
`recvfrom` 101 (99 `<10us`, 2 `<100us`), then start-up calls (`mmap` 8,
`close`/`fstat`/`mprotect`/`brk` 3 each, ...). The 2 errors are `ioctl` (1) and
`access` (1).

## What it shows

- **The slow buckets are `fsync`.** In io-intensive, `fsync` is one per message
  (2,072 fsyncs for 2,072 `recvfrom`s) and is the only syscall in the `<1ms` and
  `<10ms` buckets: 2,069 of the required histogram's 2,069 `<1ms` calls and all
  3 `<10ms` calls. This confirms the report's Q3 explanation. On this NVMe
  machine `fsync` lands in `<1ms`; on the VMware disk it lands in `<10ms`
  (`docs/REPORT-alex.md`), same syscall, slower disk.
- **The `<100us` bucket is mostly `write`** (2,074 of 2,143: the write before each
  `fsync`), and
  `recvfrom` mostly finds the message already queued (`<10us`).
- **`clock_gettime` is a real syscall here**, one per message: the machine runs on
  the HPET clocksource (stress-ng warns about it), so the vDSO falls back to the
  kernel. A quarter of the consumer's syscalls are timestamps.
- **The required `syscall_errors` are explained**: in market-data the two errors
  are one `ioctl` and one `access` at start-up (strace confirms: the loader's
  `access("/etc/ld.so.preload")` → `ENOENT` and the C library's
  `ioctl(1, TCGETS2)` → `ENOTTY` on the redirected stdout), not the message
  path, which has none.
- market-data/unix: `recvfrom` ≈ 100 (101: the 100 messages plus the last one,
  which returns 0 when the producer closes the socket, as strace shows).

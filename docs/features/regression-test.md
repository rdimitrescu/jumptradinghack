# E (#13): regression test on per-message counts

## What it does

`tools/regress.py` fails a build when a new version of an app makes more
syscalls per message than the committed baseline. It:

1. builds the observer and the io-intensive producer/consumer pair for `--target`;
2. runs the producer, then the consumer under the observer in launch mode
   (`observer -- consumer`, **no feature flags**, so only the required Sample
   keys and the existing eBPF counters), in a scratch directory, so the workload
   tree stays clean;
3. computes **syscalls/msg** = Σ `syscall_count` over all Samples ÷ messages,
   where messages = lines the consumer wrote to `updates.log` (one per packet
   processed; exact, needs no observer feature);
4. compares with `tools/regress-baseline.json` and prints a verdict block.

```text
tools/regress.py record --target net-iovec --name net-consumer --runs 3   # write baseline
tools/regress.py check  --target io-net    --name net-consumer             # gate
```

`--name` is the baseline key: the same app in two versions shares one name.
Exit status: **0** pass, **1** regression, **2** setup/run error (a crash never
looks like a regression). CI job: `.github/workflows/regress.yml`.

## What is compared, thresholds

| Metric | Gates | Rule |
| ------ | ----- | ---- |
| syscalls/msg | yes | FAIL if candidate > max(baseline × 1.10, baseline + 0.05) (`--tolerance`) |
| messages | no | shown, so a short run is visible |
| wall time | no | informational: timings are noisy, never gate |

Context switches and page faults per message are **not** compared: the observer
does not report them (the issue allows dropping them). Timing-based gates are
out of scope.

## How it was checked

VM, 20 CPUs, kernel 7.0.0-1007-vmware, observer through `sudo -n`.

| Check | Result |
| ----- | ------ |
| `record --target net-iovec --runs 3` | 20266 syscalls / 10000 msgs in all 3 runs: 2.0266 syscalls/msg |
| `check --target net-iovec` (baseline vs itself) | PASS, exit 0 |
| same, with 4 pinned busy loops (`taskset -c N sh -c 'while :; do :; done'`) on the consumer's CPUs | 20266-20267 syscalls, PASS, exit 0 |
| `check --target io-net` (net-sock as the "new version") | 30108 syscalls, 3.01/msg, **FAIL**, exit 1 |
| `check --target io-nope` | `REGRESSION ERROR`, exit 2 |

## Example output

```text
REGRESSION net-consumer: io-net vs baseline net-iovec (tolerance +10%)
  syscalls/msg       2.03 ->     3.01  (x1.49)  limit 2.23  FAIL
  messages          10000 ->    10000  (informational)
  wall time          0.3s ->     0.3s  (informational, noisy: never gates)
REGRESSION net-consumer syscalls/msg 2.03 -> 3.01 (x1.49) verdict: FAIL
```

## What it shows

- **Counts are deterministic, timings are not.** Three runs, with or without a
  CPU hog next to the consumer, gave the same 20266 syscalls (±1). A 10 %
  tolerance has huge headroom, so the gate is reliable on a shared CI runner.
- **The iovec vs net-sock demo: ×1.49, not ×50.** Both consumers do a `write` and
  an `fsync` per message (`SYNC_INTERVAL 1`), about 2 syscalls/msg, which both
  versions share. The only difference is the read path: net-sock-iovec does one
  `readv` per 64 packets (0.016 reads/msg), net-sock one `recv` per packet (1.0).
  The measured delta is 30108 − 20266 = 9842 syscalls ≈ 10000 − 10000/64: exactly
  one extra `recv` per message. The PLAN's "0.02 → 1.00" is that read-only view;
  the observer's total `syscall_count` cannot separate reads from writes without
  a per-syscall breakdown, so the gate reports the honest total.
- The regression is invisible to timings in this demo (0.3 s both ways), and
  caught by counts.

## Notes

- With `--latency`, a `{"event":"message"...}` line was once seen printed in the
  middle of a Sample line (between the required keys and the A1 keys), making
  both lines invalid JSON. This tool avoids it by running with no flags; its
  parser also skips lines that are not JSON.
- The baseline was recorded on the VM above; start-up syscalls are < 1 % of the
  10000 messages, so it holds on the CI runner's kernel too (see the CI run).

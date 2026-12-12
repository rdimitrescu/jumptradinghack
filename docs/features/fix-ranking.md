# B: Fix ranking (counterfactual p99)

## What it does

A3 names the task that held the consumer's CPU while each message waited. B turns
that into a ranked list of fixes: **for each culprit, what would p99 be if it
were gone?** At the end of the run it prints one line:

```json
{"event":"fix_ranking","scope":"run","confidence":"estimate","messages":100,"p99_us":568.889,
 "fixes":[{"fix":"isolate CPU 3 from sh (pid 363882)",
           "culprit":{"comm":"sh","pid":363882,"cpu":3,"ran_us":48552.386,"messages":100},
           "p99_after_us":118.240,"gain_us":450.649,"gain_pct":79.2}]}
```

(Recorded before DI1, #49. Since then each culprit also ends with
`"pids":[...]`, after `messages`.)

| Key | Meaning |
| --- | ------- |
| `scope` | `run`: every message of the run (not reset per Interval). |
| `confidence` | Always `estimate`: nothing was changed, the number is computed. |
| `messages`, `p99_us` | Messages seen and their measured p99 (same index rule as the Sample's `message_latency_us.p99`). |
| `fixes` | Up to 5, best first (lowest `p99_after_us`). A run with no culprit has `"fixes":[]`. |
| `fix` | The action: `isolate CPU <cpu> from <comm> (pid <pid>)`, or `(pids <p1>, <p2>, ...)` when the group has several. |
| `culprit` | The culprit (A3), grouped by command (`comm`) and CPU since DI1 (#49): `pid` is the first pid seen, `pids` lists all of them (at most 16), `ran_us` is their total run time inside the consumer's `wait_cpu`, `messages` the number of messages the group delayed. Different comms are never merged. |
| `p99_after_us` | p99 with that culprit's contribution removed. |
| `gain_us`, `gain_pct` | `p99_us - p99_after_us`, and as a % of `p99_us`. |

Turned on with **`--rank`** (implies `--culprit`, `--breakdown`, `--latency`), e.g.
`observer --rank -- ./md-unix-consumer`. Single enable point: `blame_cfg.rank`
(`observer/blame_api.h`). User space only: no BPF code was added. With no flags
the output is unchanged, and the Sample keys are not touched; the ranking is a
separate event line printed after the last Sample.

## Method

`observer/rank.c` keeps, for every message of the run, its latency and its A3
culprit with that culprit's run time inside the message's `wait_cpu`
(`culprit.ran_us`). Culprits are grouped by comm: `stress-ng --cpu 2` is two
workers with one name, and removing one of them leaves the other on the CPU, so
the group is ranked (and moved, by D's fix) as one. For each of the 16 culprit
groups with the most run time:

1. counterfactual latency of each message = `latency - contribution`, where
   `contribution` is the group's `ran_us` for the messages it delayed and 0
   for the others (never below 0);
2. sort and take p99 again;
3. rank the culprits by that p99, lowest first.

It costs O(culprits × n log n) once, at the end of the run, and 24 bytes per message.

### Why it is an estimate

- It assumes the freed CPU time goes to the consumer and nothing else takes it.
- It removes only `wait_cpu`. Delays the culprit causes indirectly stay: while the
  consumer waits, later messages pile up in the socket (`queued_us`), and that
  extra queueing is not taken off. So the estimate is **conservative**: the real
  p99 after the fix is usually lower (see the check below).
- Per message A3 only gives the biggest culprit's time; when several tasks share
  one wait, the others are not ranked for that message.

## How it was checked

1. **Unit test** (`observer/rank_test.c`, `bazel test //...`): 97 messages at
   10 µs, one at 12 µs delayed 2 µs by a `kworker`, two at 1000 µs delayed 900 µs
   by `sh`. Expected and checked: `p99_us` 1000, `sh` first with `p99_after_us`
   100 (90 %), `kworker` second with no gain; an empty run prints nothing; a
   run without culprits prints `"fixes":[]`; comms are JSON-escaped.
2. **Acceptance: noisy neighbour, then the same run without it.** Dev machine
   (20 CPUs, kernel 7.0.0-1007-vmware), `sudo -n`, market-data/unix, consumer
   pinned to CPU 3, 100 messages each run:

   ```bash
   cd market-data/unix-sock
   taskset -c 3 sh -c 'while :; do :; done' &      # the noisy neighbour
   bazel-bin/market-data/md-unix-producer &
   sudo -n bazel-bin/observer/observer --rank -- taskset -c 3 bazel-bin/market-data/md-unix-consumer
   kill %1                                          # then rerun without it
   ```

## Result

| | p99 |
| --- | --- |
| with the busy loop (`sh`, pid 363882) on CPU 3, measured | 568.9 µs |
| **estimate** without it (`p99_after_us`) | **118.2 µs** (-79.2 %) |
| rerun without it, measured | 79.9 µs |

- The neighbour is ranked first (the only culprit: it delayed all 100 messages,
  100 % of `wait_cpu` attributed), with a large p99 drop.
- The estimate gets 450.6 µs of the measured 489.0 µs drop (92 %). The 38 µs it
  misses is mostly indirect queueing: average `queued_us` was 68.7 µs with the
  neighbour against 45.0 µs without it, and the rest is run-to-run noise
  (clean p99 79.9 µs vs p50 44.6 µs). As expected, the estimate errs on the
  conservative side.

## What it shows

A3 says who was in the way; B says which fix is worth doing first and roughly
how much it buys, before doing it. Rerunning after the fix (G, the loop) turns
the estimate into a measurement, which is how the check above was done by hand.
D (`--diagnose`) gives the same number per finding as `expected_p99_us.after`;
since DI2 (#50) it computes it itself for every finding
(`diagnose_p99_without_group()`, `observer/diagnose.c`), with the same method.

# K: Demo script and final run (#43)

## Demo: `demo/demo.sh`

The story, told in the TUI (TUI-first since DI13, #61). Every step runs a real workload
under the observer with every feature and `-d $DUR` (default 5 s), so D's findings arrive
at the end of the run and the step stops on the TUI's final frame (press `q` to go on).
`--auto` runs straight through and prints each final frame instead
(`tools/tui.py --once`); `demo/demo.sh --auto | tee demo/expected-output.txt` records
plan B.

```console
demo/demo.sh                 # live, one TUI per step
CPU=7 demo/demo.sh --auto    # no pauses, final frames on stdout
```

Warm-up, before step 1: `bazel build //...`, the `sudo -n` rule for the observer,
python3 + rich, that `$CPU` exists, and which agent the loop uses (`--agent`, #60,
when it is built; otherwise the scripted agent).

| Step | Run | What the final frame shows |
| ---- | --- | -------------------------- |
| 1. Clean | market-data/unix, consumer pinned to `$CPU` | `µblame no findings: nothing to fix` |
| 2. Noisy neighbour | two busy loops (`taskset -c $CPU sh -c 'while :; do :; done'`) on the consumer's CPU | `cpu_contention`: culprit `sh`, `$ taskset …` fix, p99 before → after |
| 3. CPU quota | consumer in a `systemd-run --user --scope -p CPUQuota=$QUOTA` (default 1 %) | `cpu_quota_throttling`: the cgroup, its quota, the `cpu.max` fix |
| 4. fsync | io-intensive/unix, no interference | `slow_consumer` naming `fsync` (#55), its fix shown as advice, not a command |
| 5. The loop | `tools/agent_loop.py --cpu $CPU --tui` (busy loops when stress-ng is missing) | both runs in the TUI, the agent's proposal and allowlist decision, then p99 before / predicted / measured and FIXED / NOT FIXED |

The steps launch the workloads themselves (producer first, from the variant directory),
so they don't need stress-ng and they don't write to `results/`. The neighbour is a pair of
pinned busy loops.

A run that misses its interference is run again, at most 3 times, and the demo says so.
This happens for the quota: a 100-message burst sometimes fits in one quota period, so
about 1 run in 3 is not throttled (measured: 1 % gave p99 53 ms, 99 ms, 0.2 ms; 0.5 % gave
200 ms, 0.14 ms, 200 ms, 0.14 ms, 198 ms).

**Plan B, offline.** Each step's JSON lines are saved in `$OUT/<step>.jsonl` (default
`~/.cache/ublame-demo`; `1-clean`, `2-neighbour`, `3-quota`, `4-fsync`, and `5-loop` for
the loop's `fix_verdict` line, which replays the before/after panel; `--auto` only). `tools/tui.py $OUT/2-neighbour.jsonl --replay` replays
the frames without root or workloads; `--once` prints the final frame.

Each step is the observer's `--all` output piped through `tee` into `tools/tui.py`.
That is what `--tui` does, but `--tui` and `-o` are exclusive, and the pipe keeps a copy.

Checked with `CPU=7 demo/demo.sh --auto` (DI11, #59; concurrent with other workers' runs on
the same machine), and recorded as `demo/expected-output.txt`: clean → no findings; neighbour →
`cpu_contention` (`sh`, `HIGH −96%`, p99 3.56 ms → 161 µs); quota → `cpu_quota_throttling`
(`HIGH −97%`, 28.3 ms → 843 µs); fsync → `slow_consumer` (`fsync`, 1 per message, `UNKNOWN`,
advice, not a command); loop → FIXED, p99 3.58 ms → 178 µs (estimate 149 µs; the agent also
moved the second loop, `also_moved`). No step skipped or retried. Every finding key added by
DI1-DI10 shows in the frames: `pids`, `impact` (the badge), `wait_share_pct` ("% of the wait"),
`explained_pct`, `breakdown_p99_us` ("p99 msgs"), `evidence.sched` (with `quota_pct` and
`vol/msg`) and `evidence.observer` ("µblame … µs/msg").

## Final run: `demo/final-run.sh`

The single run the report is built on, after the 15:30 freeze, on one machine:

1. all 18 combinations with `./run.sh` (launch mode, required Samples) → `results/`;
2. the four interference scenarios (`--culprit`) → `results/scenarios/`;
3. `results/ENVIRONMENT.md`: date, commit, kernel, CPU, clocksource, libbpf, stress-ng;
4. `bazel test //...` and the smoke test, so the committed results match a green build.

Then commit `results/` with the commit it was built from.

## Status

- Demo script: TUI-first (DI13, #61), checked with `--auto`; `demo/expected-output.txt` re-recorded with `CPU=7 demo/demo.sh --auto`.
- Final run: script ready; to be run after the freeze (this issue stays open until then).

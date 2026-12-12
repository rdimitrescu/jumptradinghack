# G: Agent loop (#15): µblame judges, the agent acts

## What it does

`tools/agent_loop.py` closes the loop from finding to verified fix:

1. Runs the consumer under `µblame --diagnose`, pinned to one CPU, with a noisy
   neighbour on the same CPU: `stress-ng --cpu 2` when it is installed, otherwise
   two pinned busy loops (`taskset -c CPU sh -c 'while :; do :; done'`, comm `sh`),
   which is what `demo/demo.sh` uses (stress-ng is not installed on the dev machine).
2. Reads D's finding line: culprit, evidence, and the exact `fix` command.
3. The **agent** applies the fix, but only from an allowlist:
   `taskset -a -cp CPUS PID` for a process the user owns (a culprit group with
   several pids gets one `taskset` per pid joined with `; `; every part must pass
   or none is applied), or
   `echo '<quota> <period>' > /sys/fs/cgroup/user.slice/.../cpu.max` for the user's own cgroup.
   Anything else is refused.
4. µblame reruns the same workload and **judges**: did p99 drop as estimated?
5. Prints a verdict, and one JSON line for CI or an LLM agent:

```json
{"event":"fix_verdict","finding":"cpu_contention","fix":"taskset -a -cp 0-14 1737727",
 "p99_before_us":3526.155,"p99_estimated_us":961.088,"p99_after_us":430.921,
 "gain_pct":87.8,"verdict":"FIXED","findings_left":[]}
```

The agent here is deliberately a small script. Any agent, an LLM included, gets the
same input (the finding line) and is judged by the same rerun. µblame never applies a
fix itself.

```console
tools/agent_loop.py                         # market-data/unix, last CPU
tools/agent_loop.py --cpu 3 --workload io-intensive --ipc net
```

It is also step 8 of `demo/demo.sh`.

## How it was measured

Bare metal, Ryzen 7 7735HS, kernel 7.0.0-44-generic, stress-ng 0.20.01, `sudo -n` observer.
Two consecutive runs:

| Run | p99 before | D's estimate | p99 after | Verdict |
| --- | ---: | ---: | ---: | --- |
| 1 | 3.53 ms | 961 µs | 431 µs (−88 %) | FIXED, no findings left |
| 2 | 4.43 ms | 1.74 ms | 414 µs (−91 %) | FIXED, no findings left |

## What it shows

- The finding is actionable as written: the agent runs D's own command and the problem goes
  away; the rerun finds nothing left to fix.
- The estimate is **conservative**. The runs above predate DI1 (#49): D (via B) then
  named one stress-ng worker per finding and estimated removing that one, while the
  agent moved both workers, so the real gain was larger than the estimate. Since DI1,
  B and D group culprits by command: the finding's `culprit.pids` lists every pid of
  that comm, the fix moves all of them, and the estimate removes all of them. When A3
  saw only one pid of the group (market-data's single burst can sit behind one busy
  loop for the whole run), the agent still moves the other same-comm processes of the
  neighbour's session on that CPU and lists them in the verdict as `"also_moved"`, so
  a gap between estimate and rerun is visible instead of hidden.
- "Within the estimate" is checked as: after ≤ 1.2 × estimated after, or ≥ 20 % better than
  before.

## Limits

- Quota findings: the demo's quota lives in a transient `systemd-run --scope` that ends
  with the run, so there is no cgroup left to fix on the rerun; the loop says so instead of
  pretending. In production the fix goes to the service's own cgroup.
- The allowlist is the safety boundary: no root actions, no other users' processes.

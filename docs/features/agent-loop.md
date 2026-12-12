# G: Agent loop (#15): µblame judges, the agent acts

## What it does

`tools/agent_loop.py` closes the loop from finding to verified fix:

1. Runs the consumer under `µblame --diagnose`, pinned to one CPU, with
   `stress-ng --cpu 2` on the same CPU (a noisy neighbour).
2. Reads D's finding line: culprit, evidence, and the exact `fix` command.
3. The **agent** applies the fix, but only from an allowlist:
   `taskset -a -cp CPUS PID` for a process the user owns, or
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
- The estimate is **conservative**. D (via B) names one stress-ng worker per finding and
  estimates removing that one; `stress-ng --cpu 2` has two workers, each its own process.
  The agent applies the fix to the culprit's **whole process group** (both workers), as a
  person would, so the real gain is larger than the estimate. This is the agent's choice,
  stated here; B grouping culprits by command (note on #10) would make the estimate match.
- "Within the estimate" is checked as: after ≤ 1.2 × estimated after, or ≥ 20 % better than
  before.

## Limits

- Quota findings: the demo's quota lives in a transient `systemd-run --scope` that ends
  with the run, so there is no cgroup left to fix on the rerun; the loop says so instead of
  pretending. In production the fix goes to the service's own cgroup.
- The allowlist is the safety boundary: no root actions, no other users' processes.

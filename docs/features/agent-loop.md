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
{"event":"fix_verdict","agent":"scripted","proposed":"taskset -a -cp 0-14 1737727",
 "finding":"cpu_contention","fix":"taskset -a -cp 0-14 1737727",
 "p99_before_us":3526.155,"p99_estimated_us":961.088,"p99_after_us":430.921,
 "gain_pct":87.8,"verdict":"FIXED","findings_left":[]}
```

The default agent is deliberately a small script: it takes the `fix` of the finding with
the highest `impact.gain_us` (#53; without `impact` keys, the first finding with a fix).
Any other agent, an LLM included, plugs in with `--agent` (below), gets the same input and
is judged by the same rerun. µblame never applies a fix itself.

```console
tools/agent_loop.py                         # market-data/unix, last CPU
tools/agent_loop.py --cpu 3 --workload io-intensive --ipc net
```

It is also step 8 of `demo/demo.sh`.

## Plugging in your own agent

`--agent CMD` (#60) replaces the scripted agent with any program. µblame still diagnoses
and judges; the agent only **proposes**, and the allowlist decides whether anything runs.

```console
tools/agent_loop.py --agent ./my_bot.sh
tools/agent_loop.py --agent 'jq -r .fix | head -1'      # "agent" that echoes the top fix
tools/agent_loop.py --agent "claude -p 'The JSON lines on stdin are latency findings from a profiler. Reply with exactly one line: the \"fix\" command of the finding to apply, copied verbatim, with no quotes, code fences or other text; or an empty reply if no fix should be applied.'"
```

The contract:

| | |
| --- | --- |
| CMD | a shell command (`sh -c`), started after the first µblame run, in its own process group |
| stdin | every `finding` line, then the `fix_ranking` line, as JSON lines. Findings with a fix come first, highest `impact.gain_us` first (the scripted agent's order), so `head -1` is the scripted pick |
| stdout | exactly **one line**: the command to apply. Empty = "no fix". Surrounding whitespace is ignored |
| time | 60 s, then the process group is killed |
| refused | non-zero exit, timeout, more than one line, or a command not on the allowlist. The loop says why, nothing runs, the verdict is `NOT APPLIED` |

The allowlist (`apply_fix()`), the same for every agent:

- `taskset -a -cp CPUS PID` for a process the user owns, or several of them joined with `"; "`
  (one per culprit pid, #49); every part is checked before any is applied;
- `echo '<quota|max> <period>' > /sys/fs/cgroup/user.slice/.../cpu.max` for the user's own cgroup
  (no `..` in the path).

Anything else, `rm -rf /` included, is "refusing: not on the allowlist". The command is never
given to a shell: `taskset` runs with an argument list, `cpu.max` is written from Python.

The verdict gains two keys: `agent` (the CMD, or `"scripted"`) and `proposed` (what it
answered), next to the finding's own `fix`, so a wrong proposal is visible. The verdict is
judged against the finding whose `fix` equals the proposal, else the top finding. A refused
proposal still prints a verdict line, with `p99_after_us` null and `refused` saying why:

```json
{"event":"fix_verdict","agent":"echo \"rm -rf /\"","proposed":"rm -rf /","finding":"cpu_contention",
 "fix":"taskset -a -cp 0-14,16-19 721136","p99_before_us":440.375,"p99_estimated_us":226.182,
 "p99_after_us":null,"gain_pct":null,"verdict":"NOT APPLIED","refused":"not on the allowlist or not the user's"}
```

`--tui` works with `--agent`: the agent panel shows the CMD, its proposal and the allowlist
decision (✓ applied, ✗ refused), then the before/after bars, or `NOT APPLIED`.

Measured with `--cpu 15` (2 pinned busy loops, no stress-ng), market-data/unix, on a 20-CPU
machine with other workloads running at the same time, so timings are noisy:

| Agent | Proposed | p99 before | estimate | p99 after | Verdict |
| --- | --- | ---: | ---: | ---: | --- |
| `echo "rm -rf /"` | `rm -rf /` | 440 µs | 226 µs | – | NOT APPLIED, nothing ran |
| `jq -r .fix \| head -1` | `taskset -a -cp 0-14,16-19 723861` | 3.33 ms | 250 µs | 116 µs (−97 %) | FIXED, no findings left |
| `claude -p '…'` (above) | `taskset -a -cp 0-14,16-19 726514` | 4.46 ms | 1.18 ms | 122 µs (−97 %) | FIXED, no findings left |
| scripted (no `--agent`) | `taskset -a -cp 0-14,16-19 724393` | 2.83 ms | 211 µs | 123 µs (−96 %) | FIXED, no findings left |

`claude -p` answered in about 5 s with the finding's own fix, copied verbatim.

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
- The allowlist is the safety boundary: no root actions, no other users' processes. With
  `--agent` it is the only thing between an LLM's answer and the machine.

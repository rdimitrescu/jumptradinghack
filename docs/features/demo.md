# K: Demo script and final run (#43)

## Demo: `demo/demo.sh`

The 3-minute story, end to end, in one script. By default it pauses before each
step (press Enter) for presenting live; `--auto` runs straight through.
`demo/expected-output.txt` is the recorded transcript (plan B if anything fails live):

```console
demo/demo.sh                 # live, step by step
demo/demo.sh --auto | tee demo/expected-output.txt
```

| Step | What the audience sees |
| ---- | ---------------------- |
| 1. The required observer is blind | cpu-intensive/shm: 68 s at 100 % CPU, 8 syscalls in total |
| 2. Clean run | TUI frame: latency mostly queueing, p50 ≈ 0.25 ms |
| 3. Noisy neighbour (`stress-ng` on the consumer's core) | latency ×20, 87 % "waiting for a CPU", culprit `stress-ng-cpu` |
| 4. CPU quota 1 % | latency ≈ 100–200 ms, waiting for a CPU, but culprits cover a small share: throttling, not contention |
| 5. Cost | BPF run time per message (≈ 14 µs per message, ≈ 4 % of p50 on this run) |
| 6. Findings and fix ranking (D, B) | runs automatically once `--diagnose` / `--rank` are built; skipped otherwise |
| 7. CI regression gate (E) | `tools/regress.py check --target io-net` against the net-iovec baseline: syscalls/msg 2.03 → 4.01, **FAIL**, with the reason |

Each step runs real workloads (`scenarios/run.sh`, `tools/regress.py`); the whole demo takes about a minute.

## Final run: `demo/final-run.sh`

The single run the report is built on, after the 15:30 freeze, on one machine:

1. all 18 combinations with `./run.sh` (launch mode, required Samples) → `results/`;
2. the four interference scenarios (`--culprit`) → `results/scenarios/`;
3. `results/ENVIRONMENT.md`: date, commit, kernel, CPU, clocksource, libbpf, stress-ng;
4. `bazel test //...` and the smoke test, so the committed results match a green build.

Then commit `results/` with the commit it was built from.

## Status

- Demo script: done, checked with `--auto` (transcript in `demo/expected-output.txt`).
- Final run: script ready; to be run after the freeze (this issue stays open until then).

# Feature catalogue

The features of **µblame**, taken from `docs/PLAN.md`, the team plan. Nothing
else gets built. Each row has its issue (label `feature`). Features are
shared, not assigned: anyone picks one up by claiming it (`docs/WORKFLOW.md`). Other ideas exist
only as issues labelled `idea` (#17-#41): decide before building any of them.

**Feature freeze: 15:30. Handover: 17:00.** If time runs short, cut in this
order: agent loop (G) → regression test (E) → fix ranking (B). The minimum that
still wins: foundation + A + C + report.

Size: **S** < 1 h, **M** 1-2 h, **L** > 2 h.

## Act 1: Foundation

| ID | Issue | Feature | Size | Depends on |
| -- | ----- | ------- | ---- | ---------- |
| F1 | #4 | ✅ Done (`24a215a`). Launch mode `observer -- <cmd>`: the Observer starts the Target, attaches, then lets it run, so market-data and every first syscall are seen; `run.sh` defaults to it | M | none |
| F2 | #6 | `.gitignore` for workload output (`updates.log`) | S | none |

## Act 2: The product

| ID | Issue | Feature | Size | Depends on |
| -- | ----- | ------- | ---- | ---------- |
| A1 | #7 | Per-message latency: on `recvfrom`/`read`/`readv` exit, read `PacketData` from the user buffer and compute latency in the kernel; events through a ring buffer. Own BPF file (`observer/blame.bpf.c`) with its own skeleton | L | none |
| A2 | #8 | Breakdown of each message's latency: queued / waiting for CPU / kernel delivery (`sched_wakeup`, `sched_switch`) | M | A1 |
| A3 | #9 | Culprit: who held the consumer's CPU between wakeup and switch-in (comm, pid, duration); IRQ/softirq if time allows | M | A2 |
| B | #10 | Fix ranking: counterfactual p99 per culprit, userspace only | M | A3 |
| C | #11 | Own cost: `bpf_enable_stats` run time per program in every Sample, plus a with/without benchmark (5 runs, mean and deviation) | S | none |
| D | #12 | Structured diagnostic JSON (`finding`, `culprit`, `evidence`, `fix`, `expected_p99_us`, `confidence`) | S | A3 |

## The product: CLI

| ID | Issue | Feature | Size | Depends on |
| -- | ----- | ------- | ---- | ---------- |
| P | #47 | µblame CLI: one grep-like command, every feature behind a `--flag` (`--latency`, `--breakdown`, `--culprit`, `--cost`, ...), filters like `--slower-than`; no flags = the required output, byte-identical. The TUI (#37) wraps it | L | each feature plugs in as a flag |

## Act 3: The loop

| ID | Issue | Feature | Size | Depends on |
| -- | ----- | ------- | ---- | ---------- |
| E | #13 | CI regression test on counts (syscalls/msg, context switches/msg, page faults/msg); demo: `io-intensive/net-sock-iovec` vs `io-intensive/net-sock` | M | none |
| G | #15 | Agent loop demo: an agent applies the suggested fix, µblame reruns and confirms the p99 change | M | B, D |

## Act 4: Scenarios

| ID | Issue | Feature | Size | Depends on |
| -- | ----- | ------- | ---- | ---------- |
| F | #14 | Scenarios with cgroups and stress-ng: CPU quota, memory limit, noisy neighbour on the consumer's core | M | none |

## Report and demo

| ID | Issue | Feature | Size | Depends on |
| -- | ----- | ------- | ---- | ---------- |
| H | #16 | Plot script for `results/*.json` (graphs for `REPORT.md`) | S | none |
| J | #42 | Final root `REPORT.md` | M | all features |
| K | #43 | Demo script and final run | M | all features |

## Code quality: testing pipeline

| ID | Issue | Feature | Size | Depends on |
| -- | ----- | ------- | ---- | ---------- |
| T1 | #44 | CI on every push: `bazel build //...`, `clang-format`, `shellcheck`, README badge | S | none |
| T2 | #45 | Unit tests for user-side helpers (`bazel test //...`), run in CI | S | T1 |
| T3 | #46 | BPF smoke test: launch mode on market-data must produce data; locally and in CI if the runner allows | M | T1 |

# P: the µblame CLI (#47)

## What it does

The observer becomes one command you use like `grep`: small, pipe-friendly,
JSON lines on stdout, every capability behind a flag.

```text
ublame [FEATURES] [FILTERS] [OUTPUT] -- COMMAND [ARGS...]
ublame [FEATURES] [FILTERS] [OUTPUT] -p PID
ublame PID                         (assignment form, used by run.sh)
```

| Group | Flags |
| ----- | ----- |
| Target | `-- COMMAND` (launch mode, F99), `-p/--pid PID` |
| Features | `--latency` (A1), `--breakdown` (A2), `--culprit` (A3), `--cost` (C), `--diagnose` (D), `--rank` (B), `--sched` (I05/I06), `--per-syscall` (I01), `--all` |
| Filters | `--slower-than T` (`50us`, `2ms`, `1s`; bare number = µs), `--symbol SYM` |
| Output | `--tui` (live view instead of JSON, see below), `-i/--interval T` (default 1s), `-d/--duration T`, `-o/--output FILE`, `-q/--quiet`, `-v/--verbose`, `-h/--help` |

Flags imply what they need: `--culprit` → `--breakdown` → `--latency`; a filter
turns on `--latency`. `--rank` → `--culprit`. `--diagnose` → `--rank`, `--culprit`,
`--breakdown`, `--latency`, plus `--sched` and `--per-syscall` (run totals as D's
`evidence.sched` and `wait_share_pct`, DI6 #54) and `--cost` (`evidence.observer`,
DI10 #58). With no feature flag but `--tui`, everything is on, as with `--all`.

## Rules it keeps

- **No flags = the assignment's output, byte for byte.** `run.sh` and grading are
  unchanged (`observer PID` and `observer -- COMMAND` still work).
- **Off means not loaded.** Without `--latency` (or a flag implying it) the A1/A2
  skeleton (`blame.bpf.c`) is never opened, so it costs nothing.
- **Filters only drop message event lines.** Samples always print, and their
  per-Interval aggregates (message count, p50/p99, breakdown averages) still cover
  every message.
- Unknown flags or a missing target exit with status 2 and a hint; `--help` exits 0.
- `ublame` is a Bazel alias of `//observer:observer`, so the sudoers rule and
  `run.sh` keep using `bazel-bin/observer/observer`.

## Implementation

`observer/cli.{c,h}`: `getopt_long` with `+` (stop at the first non-option, so the
command keeps its own flags), duration parsing (`cli_parse_duration_us`), no BPF
and no I/O, so it is unit-tested (`observer/cli_test.c`, `bazel test //...`).
`main.c` only reads `struct cli_opts`; `blame_configure()` passes the breakdown
switch and the filters to the A1/A2 module.

## How it was checked

Bare metal, kernel 7.0.0-44-generic, `sudo -n`.

| Check | Result |
| ----- | ------ |
| `./run.sh market-data unix consumer` (no flags) | 1 Sample, only the required keys |
| `--latency --breakdown --slower-than 400us -- md-unix-consumer` | 48 of 100 messages printed, all ≥ 400 µs, with breakdown keys |
| `--symbol AMZN -- md-unix-consumer` | only AMZN events, Sample still printed |
| `-p <sleep pid> -d 2s -i 500ms` | 4 Samples, then exits |
| `--bogus` | `observer: unknown option '--bogus'`, exit 2 |
| `bazel test //...` | `cli_test`, `stats_test`, `bucket_test` pass |
| `docs/scripts/smoke-test.sh` | passes |

## Example pipelines

```console
# Only slow messages, as a table
sudo ublame --breakdown --slower-than 1ms -- ./md-unix-consumer \
  | jq -r 'select(.event=="message") | [.symbol,.latency_us,.wait_cpu_us] | @tsv'

# Feed the demo TUI (#37)
sudo ublame --all -- ./md-unix-consumer | tools/tui.py
```

## `--tui`

`ublame --tui ...` is the same as `ublame ... | tools/tui.py`, in one command:
the observer starts `tools/tui.py` as a child **as the invoking user** (not root,
`SUDO_UID`), pipes its JSON lines into it and keeps the terminal free of its own
messages. Alone, `--tui` turns on `--all` (latency, breakdown, culprit, cost, findings, fix
ranking); explicit feature flags are kept as given. `--tui` with `-o` is an error. When the Target exits
the TUI keeps the last frame ("target exited · Ctrl-C to quit"); Ctrl-C ends both.
`tools/tui.py` is found by walking up from the current directory, or via `$UBLAME_TUI`.

Checked in a pseudo-terminal (`script`): the TUI process runs as `alex`, renders
live, and Ctrl-C leaves no process behind. `cli_test` covers the flag.

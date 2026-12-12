# jumptradinghack

[![CI](https://github.com/rdimitrescu/jumptradinghack/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/rdimitrescu/jumptradinghack/actions/workflows/ci.yml)

## µblame: usage

`git blame`, but for microseconds: an eBPF observer that explains why each
message was slow. One command, JSON lines on stdout, every feature behind a
flag (a feature that is off loads no BPF program).

```console
bazel build //...                       # binary: bazel-bin/observer/observer (alias //observer:ublame)
O=bazel-bin/observer/observer

sudo $O 1234                            # assignment form: required syscall Sample every second
sudo $O -- ./md-unix-consumer           # launch mode: observed from its first syscall
sudo $O --latency --breakdown --slower-than 40us -- ./md-unix-consumer
sudo $O --symbol AMZN -p 1234 | jq 'select(.event=="message")'
sudo $O --tui -- ./md-unix-consumer        # live terminal view (demo)
sudo $O --help
```

| Flag | What it adds |
| ---- | ------------ |
| `--latency` | one `"event":"message"` line per message, latency read from the packet (A1) |
| `--breakdown` | `queued_us` / `wait_cpu_us` / `kernel_us` per message (A2) |
| `--culprit`, `--cost`, `--diagnose`, `--rank`, `--all` | A3, C, D, B (as they land) |
| `--slower-than T`, `--symbol SYM` | filters: drop message lines only, Samples always print |
| `--tui` | live terminal view (`tools/tui.py`) instead of JSON; alone it turns on `--culprit` |
| `-i T`, `-d T`, `-o FILE`, `-q`, `-v` | interval, duration, output file, quiet, verbose |

Details: `docs/features/cli.md`; one write-up per feature in `docs/features/`.

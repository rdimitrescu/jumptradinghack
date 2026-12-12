# jumptradinghack

[![CI](https://github.com/rdimitrescu/jumptradinghack/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/rdimitrescu/jumptradinghack/actions/workflows/ci.yml)

## Quick start

```console
git clone git@github.com:rdimitrescu/jumptradinghack.git && cd jumptradinghack
./quickstart.sh            # check, install (asks first), build, then the live TUI on io-intensive/unix
./quickstart.sh --check    # only check the prerequisites and build
```

What it automates (Ubuntu/Debian): `sudo apt-get install clang llvm libbpf-dev libelf-dev
zlib1g-dev linux-tools-common linux-tools-$(uname -r)` (bpftool); Bazel `.bazelversion` (bazelisk);
`python3 -m pip install --user -r tools/requirements.txt` (rich, for you: the TUI does not run as
root); `bazel build //...`; root for the observer (the `sudo -n` rule in `docs/WORKFLOW.md`, or your
password once); `./run.sh io-intensive unix --tui` (`q` quits). `--yes` installs without asking.

## µblame: usage

`git blame`, but for microseconds: an eBPF observer that explains why each
message was slow. One command, JSON lines on stdout, every feature behind a
flag (a feature that is off loads no BPF program).

```console
bazel build //...                       # binary: bazel-bin/observer/observer (alias //observer:ublame)
O=$PWD/bazel-bin/observer/observer
cd market-data/unix-sock                # workloads open ../updates.txt: run from the variant dir
../../bazel-bin/market-data/md-unix-producer >/dev/null &   # the producer always starts first

sudo $O --tui -- ../../bazel-bin/market-data/md-unix-consumer        # live terminal view
sudo $O --latency --breakdown --slower-than 40us -- ../../bazel-bin/market-data/md-unix-consumer
sudo $O -- ../../bazel-bin/market-data/md-unix-consumer              # required Sample only
sudo $O 1234                            # assignment form: attach to a running PID
sudo $O --help
```

The unix-socket workloads all use one fixed socket, `/tmp/producer_consumer.sock`, so two
runs on one machine (two worktrees, two agents) can pair a consumer with the other run's
producer, and one of them hangs. Check `ss -xlp | grep producer_consumer` before a run.

| Flag | What it adds |
| ---- | ------------ |
| `--latency` | one `"event":"message"` line per message, latency read from the packet (A1) |
| `--breakdown` | `queued_us` / `wait_cpu_us` / `kernel_us` per message (A2) |
| `--culprit`, `--cost`, `--diagnose`, `--rank`, `--all` | A3, C, D, B (as they land) |
| `--sched` | `cpu_time_ms` (cumulative), `cpu_percent`, `context_switches` (voluntary / involuntary), `cpu_migrations` per Sample (I05/I06) |
| `--per-syscall` | `per_syscall`: count, errors and the 5-bucket histogram per syscall name, top 10 by count plus any that failed (I01) |
| `--slower-than T`, `--symbol SYM` | filters: drop message lines only, Samples always print |
| `--tui` | live terminal view (`tools/tui.py`) instead of JSON; alone it turns on `--all` |
| `-i T`, `-d T`, `-o FILE`, `-q`, `-v` | interval, duration, output file, quiet, verbose |

Details: `docs/features/cli.md`; one write-up per feature in `docs/features/`.

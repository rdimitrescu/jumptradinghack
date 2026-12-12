# T1: CI pipeline (build and lint on every push)

## What it does

`.github/workflows/ci.yml` runs on every push to `main` and on demand
(`workflow_dispatch`), on `ubuntu-latest`. One job, `build-and-lint`:

| Step | What it checks |
| ---- | -------------- |
| Install toolchain | `clang`, `llvm`, `libbpf-dev`, `libelf-dev`, `zlib1g-dev`, `shellcheck`, and `bpftool` from `linux-tools-$(uname -r)` (the runner's own kernel; `/usr/sbin/bpftool` dispatches to it) |
| Pinned clang-format | `pipx install clang-format==21.1.8`, the version the team's Ubuntu 26.04 machines ship, so CI and dev agree on formatting |
| Kernel BTF | `ls -l /sys/kernel/btf/vmlinux`: `//observer:vmlinux_h` (and `//example:vmlinux_h`) dump it into `vmlinux.h` |
| `bazel build //...` | Every target: observer user side, the BPF object (`clang -target bpf`), the `bpftool gen skeleton` header, the example and all workloads. Bazelisk via `bazel-contrib/setup-bazel`, with Bazelisk, disk and repository caches |
| clang-format | `clang-format --dry-run --Werror --style=file observer/*.c observer/*.h` with `observer/.clang-format` (kernel style) |
| shellcheck | `shellcheck run.sh docs/scripts/*.sh` |

The workflow has no `concurrency` group, so every push gets its own run, which
points straight at the commit that broke `main`. A first version used a group and
lost runs: GitHub keeps only one pending run per group, so a newer push cancels a
queued run even with `cancel-in-progress: false`. The README has a status badge for `main`.

Out of scope: loading the BPF programs (T3 smoke test, `smoke.yml`) and unit
tests (T2, `tests.yml`); each has its own workflow.

## Scope decisions

- **clang-format covers all of `observer/`.** It is our own code, not upstream
  assignment code. When the check was added, `observer/main.c` had 7
  whitespace-only violations (continuation alignment and one long string, from
  F99). They were fixed with `clang-format -i` in the same commit (no code
  change), so the check is strict on whole files rather than only on changed lines.
  `example/` is upstream reference code and is not checked.
- **shellcheck covers `run.sh` and `docs/scripts/*.sh` in full.** Both already
  passed shellcheck 0.10 with no findings, so no files had to be excluded.
- **The clang-format version is pinned.** Different clang-format versions format
  the same code differently, so an unpinned apt package could turn CI red
  on code that is clean locally.

## How it was checked

1. **Green run on main:** the first push of the workflow (commit `6139a3f`) ran
   green, run [48964035902](https://github.com/rdimitrescu/jumptradinghack/actions/runs/48964035902)
   (1m15s; build 37 s with an empty cache). Later pushes by other agents (T2, T3,
   A1) also ran green, e.g. run
   [48964355245](https://github.com/rdimitrescu/jumptradinghack/actions/runs/48964355245)
   on `133a8ca`.
2. **Red on a mis-formatted file (acceptance):** a throwaway branch appended
   `int  badly_formatted ( void ){return 0;}` to `observer/main.c` and the
   workflow was started on it with `gh workflow run ci.yml --ref ...`. Run
   [48964191836](https://github.com/rdimitrescu/jumptradinghack/actions/runs/48964191836)
   failed at the clang-format step (build still green); the branch was then deleted.
3. Locally (Ubuntu 26.04, clang-format 21.1.8, shellcheck 0.10.0) the same three
   commands pass on `main`.

## Example output

Runner environment seen in the green run:

```text
Image: ubuntu-26.04
7.0.0-1020-azure
-r--r--r-- 1 root root 7268657 Dec 12 10:36 /sys/kernel/btf/vmlinux
bpftool v7.7.0
using libbpf v1.7
Ubuntu clang version 21.1.8 (6ubuntu1)
clang-format version 21.1.8
INFO: Found 31 targets...
INFO: Build completed successfully, 142 total actions
```

The deliberately broken run:

```text
✓ bazel build //...
X clang-format (observer/)
observer/main.c:320:4: error: code should be clang-formatted [-Wclang-format-violations]
int  badly_formatted ( void ){return 0;}
```

## What it shows

Every commit on `main` builds from a clean machine, BPF object and skeleton
included, against a kernel the team does not control (the runner's Azure
kernel), and the observer code stays in one consistent kernel style. The badge
in the README shows this.
Not covered: the BPF programs are compiled but not loaded or verified by the
kernel here (that is T3), and nothing runs as root in this workflow.

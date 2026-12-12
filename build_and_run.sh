#!/bin/bash
# Compiles everything and runs it: the 18 required combinations (run.sh, launch mode), the
# interference scenarios, the unit tests and the BPF smoke test. Output goes to results/.
# The artefacts submitted with the report are a copy in results-final/, which this script
# never writes to.
#
# Needs: Linux with BTF (/sys/kernel/btf/vmlinux), clang, libbpf-dev, bpftool, Bazel
# (Bazelisk), stress-ng, python3; root or sudo for the observer (see README.md).
set -euo pipefail
cd "$(dirname "$0")"
bazel build //...
exec tools/final-run.sh

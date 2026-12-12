#!/bin/bash
# Cross-check the observer's syscall count against strace -c on the same
# consumer process. Writes docs/verification/{observer.json,observer.log,
# strace.txt} and prints both totals.
#
# Run as your normal user (NOT with sudo); the observer and strace run through
# `sudo -n` (never prompts: needs the passwordless sudoers rule from
# docs/WORKFLOW.md, which covers both).
#
# Uses io-intensive/unix (about 11 s long): market-data finishes in a few
# milliseconds, before either tool can attach.

set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
export PATH="$HOME/.local/bin:$PATH"
bin=$root/bazel-bin
out=$root/docs/verification
mkdir -p "$out"

(cd "$root" && bazel build //... >/dev/null)
# The observer runs as root through `sudo -n` (never prompts): without a
# passwordless sudoers rule for it, fail now with a clear message.
need_sudo_rule() {
	[ "$(id -u)" -eq 0 ] && return 0
	sudo -n "$1" --help >/dev/null 2>&1 && return 0
	echo "error: 'sudo -n $1' is refused (it would ask for a password)." >&2
	echo "Run as root, or add the sudoers rule from docs/WORKFLOW.md (\"Running the observer\")." >&2
	exit 1
}
need_sudo_rule "$bin/observer/observer"
need_sudo_rule strace

pids=()
cleanup() {
	kill "${pids[@]}" 2>/dev/null || true
	wait 2>/dev/null || true
}
trap cleanup EXIT

cd "$root/io-intensive/unix-sock"
"$bin/io-intensive/io-unix-producer" >/dev/null &
pids+=("$!")
sleep 0.5
"$bin/io-intensive/io-unix-consumer" >/dev/null &
consumer=$!
pids+=("$consumer")

# shellcheck disable=SC2024 # the redirect is ours on purpose: user-owned file
sudo -n "$bin/observer/observer" "$consumer" >"$out/observer.json" \
	2>"$out/observer.log" &
pids+=("$!")

# Attach strace only once the observer's programs are attached, so the
# observer sees every syscall strace sees.
for _ in $(seq 50); do
	grep -q "Watching PID" "$out/observer.log" && break
	sleep 0.1
done

sudo -n strace -c -f -p "$consumer" -o "$out/strace.txt" &
pids+=("$!")

wait "${pids[@]}" 2>/dev/null || true
trap - EXIT

observer_total=$(grep -o '"syscall_count":[0-9]*' "$out/observer.json" |
	cut -d: -f2 | paste -sd+ | bc)
# strace attaching interrupts an in-flight syscall, seen as an unmatched exit.
observer_unmatched=$(grep -o '"unmatched_exits":[0-9]*' "$out/observer.json" |
	cut -d: -f2 | paste -sd+ | bc)
observer_errors=$(grep -o '"syscall_errors":[0-9]*' "$out/observer.json" |
	cut -d: -f2 | paste -sd+ | bc)
strace_total=$(awk '$NF == "total" { print $4 }' "$out/strace.txt")

echo "observer: $observer_total syscalls + $observer_unmatched unmatched exits," \
	"$observer_errors errors \
($(wc -l <"$out/observer.json") samples)"
echo "strace:   $strace_total syscalls"

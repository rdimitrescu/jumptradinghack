#!/bin/bash
# Cross-check the observer's syscall count against strace -c on the same
# consumer process. Writes docs/verification/{observer.json,observer.log,
# strace.txt} and prints both totals.
#
# Run as your normal user (NOT with sudo); it asks for sudo once.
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
sudo -v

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
sudo "$bin/observer/observer" "$consumer" >"$out/observer.json" \
	2>"$out/observer.log" &
pids+=("$!")

# Attach strace only once the observer's programs are attached, so the
# observer sees every syscall strace sees.
for _ in $(seq 50); do
	grep -q "Watching PID" "$out/observer.log" && break
	sleep 0.1
done

sudo strace -c -f -p "$consumer" -o "$out/strace.txt" &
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

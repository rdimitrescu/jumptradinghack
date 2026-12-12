#!/bin/bash
# Usage: ./run.sh <workload> <ipc> [role] [mode]
#   workload: market-data | cpu-intensive | io-intensive
#   ipc:      shm | unix | net
#   role:     consumer (default) | producer
#   mode:     launch (default): the observer starts the target, so it sees
#                               every syscall from the first one
#             attach:           the observer attaches to an already running PID
# Output:     results/<workload>-<ipc>-<role>.json (one JSON object per line)

set -euo pipefail

usage() {
	echo "Usage: $0 <market-data|cpu-intensive|io-intensive> <shm|unix|net> [consumer|producer] [launch|attach]" >&2
	exit 1
}

[ $# -ge 2 ] || usage
workload=$1
ipc=$2
role=${3:-consumer}
mode=${4:-launch}

case $workload in
market-data) prefix=md ;;
cpu-intensive) prefix=cpuint ;;
io-intensive) prefix=io ;;
*) usage ;;
esac

case $ipc in
shm) dir=shm ;;
unix) dir=unix-sock ;;
net) dir=net-sock ;;
*) usage ;;
esac

case $role in
consumer | producer) ;;
*) usage ;;
esac

case $mode in
launch | attach) ;;
*) usage ;;
esac

# As root the observer runs directly, otherwise through `sudo -n` (the
# passwordless sudoers rule, docs/WORKFLOW.md). Without the rule, ask for the
# password once, up front, like the original run.sh did.
sudo=()
[ "$(id -u)" -eq 0 ] || sudo=(sudo -n)

root=$(cd "$(dirname "$0")" && pwd)
cd "$root"
bazel build //... >/dev/null

bin=$root/bazel-bin
if [ ${#sudo[@]} -gt 0 ] && ! sudo -n "$bin/observer/observer" --help >/dev/null 2>&1; then
	echo "No passwordless sudo rule for the observer: asking for the password once." >&2
	sudo -v || {
		echo "error: sudo refused; run as root (sudo $0 $*)." >&2
		exit 1
	}
	sudo=(sudo)
fi
out=$root/results/$workload-$ipc-$role.json
mkdir -p "$root/results"

pids=()
cleanup() {
	kill "${pids[@]}" 2>/dev/null || true
	wait 2>/dev/null || true
}
trap cleanup EXIT

# Workloads open their input files relative to the variant directory.
cd "$root/$workload/$dir"

producer_bin=$bin/$workload/$prefix-$ipc-producer
consumer_bin=$bin/$workload/$prefix-$ipc-consumer

if [ "$mode" = attach ]; then
	"$producer_bin" >/dev/null &
	producer=$!
	pids+=("$producer")
	sleep 0.5

	"$consumer_bin" >/dev/null &
	consumer=$!
	pids+=("$consumer")

	target=$producer
	[ "$role" = consumer ] && target=$consumer

	"${sudo[@]}" "$bin/observer/observer" "$target" >"$out" &
	pids+=("$!")

	wait "$consumer" "$producer" || true
else
	# The observer starts the target and resumes it only once its BPF
	# programs are attached; it prints "Watching PID" at that point.
	log=$(mktemp)
	observe() {
		"${sudo[@]}" "$bin/observer/observer" -- "$1" >"$out" 2>"$log" &
		observer=$!
		pids+=("$observer")
		until grep -q "Watching PID" "$log"; do
			kill -0 "$observer" 2>/dev/null || { cat "$log" >&2; exit 1; }
			sleep 0.05
		done
	}

	if [ "$role" = producer ]; then
		observe "$producer_bin"
		sleep 0.5 # the producer must be listening before the consumer starts
		"$consumer_bin" >/dev/null &
		other=$!
	else
		"$producer_bin" >/dev/null &
		other=$!
		sleep 0.5
		observe "$consumer_bin"
	fi
	pids+=("$other")

	wait "$observer" "$other" || true
	rm -f "$log"
fi

# In attach mode, let the observer emit the last interval.
[ "$mode" = attach ] && sleep 1.5

echo "Observer output: $out ($(wc -l <"$out") samples)"

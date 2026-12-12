#!/bin/bash
# Interference scenarios (F, #14): the same workload under different kinds of
# interference, observed with µblame. Workloads are not modified: the consumer
# is wrapped (taskset / systemd-run --user --scope) when the observer launches it.
#
# Usage: scenarios/run.sh <baseline|neighbour|quota|quota+neighbour|memory> [workload] [ipc]
#   baseline   no interference
#   neighbour  consumer pinned to one CPU, stress-ng --cpu 2 pinned to the same CPU
#              (two pinned shell busy loops when stress-ng is not installed)
#   quota      consumer in a cgroup with CPUQuota (default 1%)
#   quota+neighbour  both at once (DI9, #57): CPUQuota and the neighbour's CPU
#   memory     consumer in a cgroup with MemoryMax (default 6M), no swap
# Defaults: market-data unix (io-intensive unix for memory).
# Output: results/scenarios/<scenario>-<workload>-<ipc>.json ('+' becomes '-')
#
# Environment: CPU (neighbour core, default: last CPU), QUOTA (e.g. 5%),
# MEMORY (e.g. 16M), FLAGS (observer flags, default: --culprit),
# OUT_DIR (default: results/scenarios).

set -euo pipefail

usage() {
	echo "Usage: $0 <baseline|neighbour|quota|quota+neighbour|memory> [market-data|io-intensive] [unix|net]" >&2
	exit 1
}

[ $# -ge 1 ] || usage
scenario=$1
case $scenario in
baseline | neighbour | quota | quota+neighbour) default_workload=market-data ;;
memory) default_workload=io-intensive ;;
*) usage ;;
esac
workload=${2:-$default_workload}
ipc=${3:-unix}

case $workload in
market-data) prefix=md ;;
io-intensive) prefix=io ;;
*) usage ;;
esac
case $ipc in
unix) dir=unix-sock ;;
net) dir=net-sock ;;
*) usage ;; # shm has no syscall to read messages from (see A1)
esac

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
bazel build //observer //"$workload":all >/dev/null 2>&1

bin=$root/bazel-bin
observer=$bin/observer/observer
out_dir=${OUT_DIR:-$root/results/scenarios}
out=$out_dir/${scenario/+/-}-$workload-$ipc.json
mkdir -p "$out_dir"

# The observer runs as root through `sudo -n` (never prompts): without a
# passwordless sudoers rule for it, fail now with a clear message.
need_sudo_rule() {
	[ "$(id -u)" -eq 0 ] && return 0
	sudo -n "$1" --help >/dev/null 2>&1 && return 0
	echo "error: 'sudo -n $1' is refused (it would ask for a password)." >&2
	echo "Run as root, or add the sudoers rule from docs/WORKFLOW.md (\"Running the observer\")." >&2
	exit 1
}
need_sudo_rule "$observer"

read -r -a flags <<<"${FLAGS:---culprit}"
cpu=${CPU:-$(($(nproc) - 1))}
quota=${QUOTA:-1%}
memory=${MEMORY:-6M}
uid=$(id -u)

# systemd-run --user needs the session bus; sudo resets the environment.
user_scope=(env "XDG_RUNTIME_DIR=/run/user/$uid"
	"DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$uid/bus"
	systemd-run --user --scope -q)

wrap=()
case $scenario in
neighbour) wrap=(taskset -c "$cpu") ;;
quota) wrap=("${user_scope[@]}" -p "CPUQuota=$quota") ;;
quota+neighbour) wrap=("${user_scope[@]}" -p "CPUQuota=$quota" taskset -c "$cpu") ;;
memory) wrap=("${user_scope[@]}" -p "MemoryMax=$memory" -p MemorySwapMax=0) ;;
esac

pids=()
cleanup() {
	kill "${pids[@]}" 2>/dev/null || true
	wait 2>/dev/null || true
}
trap cleanup EXIT

cd "$root/$workload/$dir"

if [ "$scenario" = neighbour ] || [ "$scenario" = quota+neighbour ]; then
	if command -v stress-ng >/dev/null; then
		stress-ng --cpu 2 --taskset "$cpu" --timeout 120s --quiet &
		pids+=("$!")
	else # two busy loops, as stress-ng --cpu 2
		for _ in 1 2; do
			taskset -c "$cpu" sh -c 'while :; do :; done' &
			pids+=("$!")
		done
	fi
	sleep 0.5
fi

"$bin/$workload/$prefix-$ipc-producer" >/dev/null &
pids+=("$!")
sleep 0.5

echo "== $scenario: $workload/$ipc consumer ${wrap[*]:+(${wrap[*]})}" >&2
# The output file belongs to the user, not root: redirect outside sudo.
# shellcheck disable=SC2024
sudo -n "$observer" "${flags[@]}" -q -- "${wrap[@]}" \
	"$bin/$workload/$prefix-$ipc-consumer" >"$out"

python3 "$root/scenarios/summary.py" "$out"

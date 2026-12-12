#!/bin/bash
# µblame demo (K #43, TUI-first DI13 #61): the story, told in the TUI.
#
# Usage: demo/demo.sh [--auto]
#   default  each step runs live in the TUI; it stops on the final frame,
#            press q to go on to the next step
#   --auto   no TUI, no pauses: each step prints its final frame
#            (`demo/demo.sh --auto | tee demo/expected-output.txt` records plan B)
#
# Steps (each one: the observer with every feature, `-d $DUR`, findings at the end)
#   1. clean run: market-data/unix, no interference -> no findings
#   2. noisy neighbour: two busy loops pinned to the consumer's CPU -> cpu_contention
#   3. CPU quota: the consumer's cgroup gets $QUOTA of a CPU -> cpu_quota_throttling
#   4. io-intensive/unix: the consumer fsyncs every message -> slow_consumer (#55)
#   5. the loop: an agent applies the finding's fix, µblame reruns and judges
#
# Plan B: every step's JSON lines are saved in $OUT/<step>.jsonl;
# `tools/tui.py $OUT/<step>.jsonl --replay` (or `--once`) replays it offline.
#
# Environment: CPU (consumer and neighbour core, default: last CPU), DUR (default 5s),
# QUOTA (default 1%), OUT (default ~/.cache/ublame-demo).
# Needs: bazel, python3 + rich, the sudoers rule for the observer (docs/WORKFLOW.md).

set -euo pipefail

auto=false
[ "${1:-}" = --auto ] && auto=true

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
bin=$root/bazel-bin
observer=$bin/observer/observer
cpu=${CPU:-$(($(nproc) - 1))}
dur=${DUR:-5s}
quota=${QUOTA:-1%}
out=${OUT:-${XDG_CACHE_HOME:-$HOME/.cache}/ublame-demo}
cols=${COLUMNS:-160}
uid=$(id -u)
show=${out/#$HOME/\~} # paths as printed (a recorded transcript holds no home directory)

ok() { printf '  \033[32m✓\033[0m %s\n' "$1"; }
die() {
	printf '  \033[31m✗\033[0m %s\n' "$1" >&2
	exit 1
}

# ---------------------------------------------------------------- warm-up
printf '\033[1mwarm-up\033[0m\n'
bazel build //... >/dev/null 2>&1 || die "bazel build //... failed"
ok "bazel build //..."
# The observer runs as root through `sudo -n` (never prompts).
if [ "$uid" -ne 0 ] && ! sudo -n "$observer" --help >/dev/null 2>&1; then
	die "'sudo -n $observer' is refused: add the sudoers rule from docs/WORKFLOW.md (\"Running the observer\")"
fi
ok "sudo -n observer"
python3 -c 'import rich' 2>/dev/null || die "python3 rich is missing (pip install rich)"
ok "python3 + rich"
[ -d "/sys/devices/system/cpu/cpu$cpu" ] || die "CPU $cpu does not exist (set CPU=)"
ok "CPU $cpu for the consumer and the neighbour"
if tools/agent_loop.py --help 2>/dev/null | grep -q -- '--agent'; then
	ok "agent loop: --agent available (#60)"
else
	ok "agent loop: the scripted agent (--agent not built)"
fi
mkdir -p "$out"
ok "JSON of every step saved in $show"

step() {
	printf '\n\033[1;44m %s \033[0m\n' "$1"
	shift
	for line in "$@"; do printf '  %s\n' "$line"; done
	if ! $auto; then
		read -r -p "  [Enter] " _ </dev/tty
	fi
}

pids=()
cleanup() {
	[ ${#pids[@]} -eq 0 ] || kill "${pids[@]}" 2>/dev/null || true
	pids=()
	wait 2>/dev/null || true
}
trap cleanup EXIT

# run1 NAME WORKLOAD [WRAPPER...]: producer first, then the consumer under
# µblame (every feature, -d $dur) from the workload's directory. Live: the TUI,
# until q. --auto: the final frame. Either way the JSON goes to $out/NAME.jsonl.
run1() {
	local name=$1 workload=$2 prefix
	shift 2
	case $workload in
	market-data) prefix=md ;;
	io-intensive) prefix=io ;;
	esac
	local file=$out/$name.jsonl producer
	(
		cd "$root/$workload/unix-sock"
		"$bin/$workload/$prefix-unix-producer" >/dev/null 2>&1 &
		producer=$!
		sleep 0.5
		# --all piped into tools/tui.py is what --tui does; the pipe lets tee
		# keep a copy (--tui and -o are exclusive).
		# shellcheck disable=SC2024 # the output files belong to the user
		if $auto; then
			sudo -n "$observer" --all -d "$dur" -q -- "$@" \
				"$bin/$workload/$prefix-unix-consumer" >"$file" 2>"$out/$name.err" || true
		else
			sudo -n "$observer" --all -d "$dur" -q -- "$@" \
				"$bin/$workload/$prefix-unix-consumer" 2>"$out/$name.err" |
				tee "$file" | python3 "$root/tools/tui.py" || true
		fi
		kill "$producer" 2>/dev/null || true
		wait 2>/dev/null || true
	)
	if $auto; then
		COLUMNS=$cols python3 tools/tui.py "$file" --once
	fi
}

# observe NAME WORKLOAD EXPECT [WRAPPER...]: run1, again (3 tries at most) while
# the finding EXPECT is missing. A 100-message burst sometimes fits in one quota
# period, so a run can go unthrottled; the demo says so instead of hiding it.
observe() {
	local name=$1 workload=$2 expect=$3 try
	shift 3
	for try in 1 2 3; do
		run1 "$name" "$workload" "$@"
		if [ "$expect" = - ] || grep -q "\"finding\":\"$expect\"" "$out/$name.jsonl"; then
			break
		fi
		printf '  no %s finding in run %d (the interference missed this run): again\n' "$expect" "$try"
	done
	printf '  saved: %s (findings: %s)\n' "$show/$name.jsonl" \
		"$(grep -o '"finding":"[a-z_]*"' "$out/$name.jsonl" | cut -d'"' -f4 | paste -sd, - | grep . || echo none)"
}

# systemd-run --user needs the session bus; sudo resets the environment.
user_scope=(env "XDG_RUNTIME_DIR=/run/user/$uid"
	"DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$uid/bus"
	systemd-run --user --scope -q)

step "1. Clean run: market-data/unix, consumer on CPU $cpu, nothing else there" \
	"µblame reads each message's timestamp from the packet in the kernel and splits" \
	"its latency: queued / waiting for a CPU / kernel delivery. Findings come at the end."
observe 1-clean market-data - taskset -c "$cpu"

step "2. Noisy neighbour: two busy loops on the consumer's CPU $cpu" \
	"Same workload. Latency goes up. Who took the CPU, and what is the fix?"
for _ in 1 2; do
	taskset -c "$cpu" sh -c 'while :; do :; done' &
	pids+=("$!")
done
sleep 0.5
observe 2-neighbour market-data cpu_contention taskset -c "$cpu"
cleanup

step "3. CPU quota: the consumer's cgroup gets $quota of one CPU" \
	"Waiting for a CPU again, but no other task holds it: its own quota throttles it."
observe 3-quota market-data cpu_quota_throttling "${user_scope[@]}" -p "CPUQuota=$quota"

step "4. io-intensive/unix: the consumer fsyncs every message" \
	"Nothing steals the CPU: messages queue behind a slow syscall on the message path."
observe 4-fsync io-intensive - # slow_consumer (#55): deterministic, no retry

step "5. The loop: an agent applies the fix, µblame checks it" \
	"The agent only gets the finding line and may only run allowlisted fixes." \
	"µblame reruns the same workload and judges: did p99 drop as estimated?"
# --tui: both runs, the proposal and the before/after panel in the TUI. Live, it
# needs the terminal itself (no tee); --auto prints the frames and keeps them.
if $auto; then
	tools/agent_loop.py --cpu "$cpu" --tui | tee "$out/5-loop.txt" || true
	grep '"event": *"fix_verdict"' "$out/5-loop.txt" >"$out/5-loop.jsonl" || true # the before/after panel
	printf '  saved: %s\n' "$show/5-loop.jsonl"
else
	tools/agent_loop.py --cpu "$cpu" --tui || true
fi

printf '\n  replay offline: tools/tui.py %s/<step>.jsonl --replay\n' "$show"
printf '\n\033[1;42m µblame: why each message was slow, what to fix first, at a cost it measures itself. \033[0m\n'

#!/bin/bash
# µblame demo (K, #43): the 3-minute story, end to end.
#
# Usage: demo/demo.sh [--auto]
#   default  pauses before each step (press Enter), for presenting live
#   --auto   no pauses; `demo/demo.sh --auto | tee demo/expected-output.txt`
#            records the plan-B transcript
#
# Steps
#   1. the required observer is blind: 0 syscalls at 100 % CPU
#   2. clean run: latency is mostly queueing
#   3. noisy neighbour on the consumer's core: wait_cpu, culprit named
#   4. CPU quota: wait_cpu again, but the culprits don't explain it (throttling)
#   5. what µblame costs: BPF run time per message
#   6. findings and fix ranking (D, B), if built
#   7. CI regression gate (E), if built
#   8. agent loop (G): apply the finding's fix, rerun, verdict
# Needs: bazel, stress-ng, python3 + rich, the sudoers rule for the observer.

set -euo pipefail

auto=false
[ "${1:-}" = --auto ] && auto=true

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
bazel build //... >/dev/null 2>&1
observer=$root/bazel-bin/observer/observer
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
cols=${COLUMNS:-130}

step() {
	printf '\n\033[1;44m %s \033[0m\n' "$1"
	shift
	for line in "$@"; do printf '  %s\n' "$line"; done
	if ! $auto; then
		read -r -p "  [Enter] " _ </dev/tty
	fi
}

frame() { # final TUI frame of a result file
	COLUMNS=$cols python3 tools/tui.py "$1" --once
}

has_flag() { # is a µblame feature built (no "not built yet" note)?
	local out
	out=$("$observer" "$1" -p 1 -d 1ms 2>&1 || true)
	! grep -q "not built yet" <<<"$out"
}

step "1. The required observer is blind" \
	"cpu-intensive/shm: the consumer runs at 100 % CPU for over a minute..." \
	"...and the syscall observer the assignment asks for sees almost nothing:"
python3 - <<'EOF'
import json
s = [json.loads(l) for l in open("results/cpu-intensive-shm-consumer.json")]
total = sum(x["syscall_count"] for x in s)
print(f"  {len(s)} Samples (seconds), {total} syscalls in total")
print("  Data moves through shared memory: no syscall, no kernel crossing.")
print("  A histogram of syscalls cannot say why this process is slow.")
EOF

step "2. Clean run: market-data/unix, 100 messages" \
	"µblame reads each message's timestamp from the packet in the kernel" \
	"and splits its latency: queued / waiting for a CPU / kernel delivery."
scenarios/run.sh baseline >/dev/null 2>&1
frame results/scenarios/baseline-market-data-unix.json

step "3. Noisy neighbour: stress-ng on the consumer's core" \
	"Same workload. Latency goes up ~20x. Why?"
scenarios/run.sh neighbour >/dev/null 2>&1
frame results/scenarios/neighbour-market-data-unix.json

step "4. CPU quota: the consumer's cgroup gets 1 % of a CPU" \
	"Latency goes up again, again as 'waiting for a CPU'..." \
	"...but the tasks that ran meanwhile explain only a fraction of the wait:" \
	"the CPU was free; the consumer was throttled by its own quota."
scenarios/run.sh quota >/dev/null 2>&1
frame results/scenarios/quota-market-data-unix.json

step "5. What µblame costs" \
	"Every Sample says how long the observer's own BPF programs ran."
(
	cd market-data/unix-sock
	"$root/bazel-bin/market-data/md-unix-producer" >/dev/null &
	sleep 0.5
	sudo -n "$observer" --culprit --cost -q -- \
		"$root/bazel-bin/market-data/md-unix-consumer" 2>/dev/null |
		python3 "$root/demo/cost_line.py"
	wait
)

if has_flag --diagnose || has_flag --rank; then
	step "6. Findings and fix ranking" \
		"Structured, for people, CI and agents: what to fix first and what it buys."
	FLAGS="--all" scenarios/run.sh neighbour >/dev/null 2>&1
	python3 - <<'EOF'
import json
def us(x):
    return f"{x / 1e3:.2f} ms" if x >= 1e3 else f"{x:.0f} µs"

for l in open("results/scenarios/neighbour-market-data-unix.json"):
    d = json.loads(l)
    ev = d.get("event")
    if ev == "fix_ranking":
        print(f"  fix ranking ({d.get('confidence')}), p99 now {us(d['p99_us'])}:")
        for i, f in enumerate(d.get("fixes", []), 1):
            print(f"   {i}. {f['fix']:<55} p99 -> {us(f['p99_after_us'])}  (-{f['gain_pct']:.0f} %)")
    elif ev not in (None, "message"):
        print(" ", json.dumps(d)[:200])
EOF
else
	step "6. Findings and fix ranking (D, B): not built yet, skipped"
fi

if [ -x tools/regress.py ] && [ -f tools/regress-baseline.json ]; then
	step "7. CI regression gate on counts (E)" \
		"Baseline: net-sock-iovec (one readv per 64 messages)." \
		"'New version': net-sock (one recv per message). Same app, same data." \
		"Counts per message are stable on noisy CI machines; timings are not."
	tools/regress.py check --target io-net --name net-consumer ||
		echo "  -> the gate fails, and says why (exit $?)"
else
	step "7. CI regression gate (E): not built yet, skipped"
fi

if [ -x tools/agent_loop.py ]; then
	step "8. The loop: an agent applies the fix, µblame checks it" \
		"The agent only gets the finding line and may only run allowlisted fixes." \
		"µblame reruns the same workload and judges: did p99 drop as estimated?"
	tools/agent_loop.py || true
fi

printf '\n\033[1;42m µblame: why each message was slow, what to fix first, at a cost it measures itself. \033[0m\n'

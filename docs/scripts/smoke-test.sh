#!/bin/bash
# T3 BPF smoke test: build everything, load the observer's BPF programs and
# observe a real workload end to end.
#
# Usage: docs/scripts/smoke-test.sh
#
# Runs `observer -- md-unix-consumer` (launch mode) with the market-data unix
# producer started first, like `./run.sh market-data unix consumer`, then once
# more with `--latency --breakdown` (A1 event lines interleaved with Samples,
# #48), and checks for each run:
#   - the observer exits 0
#   - it prints at least one line on stdout
#   - every line is a JSON object
#   - every Sample line (a line without an "event" key; A1 adds per-message
#     {"event":"message",...} lines) has the required keys: timestamp, pid,
#     syscall_count, syscall_errors, unmatched_exits, start_failures (ints)
#     and syscall_duration_histogram (a list of 5 ints)
#   - there is at least one Sample, and total syscall_count over them is > 0
#
# Root: as root the observer runs directly; otherwise through `sudo -n`
# (never prompts; GitHub runners have passwordless sudo, locally the
# hackathon sudoers rule must cover this worktree's bazel-bin observer).
#
# Exits 0 on success; non-zero with a "SMOKE TEST FAILED: ..." line otherwise.

set -euo pipefail

fail() {
	echo "SMOKE TEST FAILED: $*" >&2
	exit 1
}

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"

command -v python3 >/dev/null || fail "python3 is needed to check the JSON"

echo "== build"
bazel build //observer:observer //market-data:md-unix-producer //market-data:md-unix-consumer ||
	fail "bazel build failed"

bin=$(bazel info bazel-bin 2>/dev/null)
observer=$bin/observer/observer
producer=$bin/market-data/md-unix-producer
consumer=$bin/market-data/md-unix-consumer
for f in "$observer" "$producer" "$consumer"; do
	[ -x "$f" ] || fail "missing binary $f"
done

sudo=()
if [ "$(id -u)" -ne 0 ]; then
	sudo=(sudo -n)
fi

tmp=$(mktemp -d)
pids=()
cleanup() {
	local rc=$?
	[ ${#pids[@]} -eq 0 ] || kill "${pids[@]}" 2>/dev/null || true
	wait 2>/dev/null || true
	rm -rf "$tmp"
	exit "$rc" # keep the script's status, not that of kill/wait
}
trap cleanup EXIT

# The output check, shared by both runs.
cat >"$tmp/check.py" <<'EOF'
import json, sys

INT_KEYS = ["timestamp", "pid", "syscall_count", "syscall_errors",
            "unmatched_exits", "start_failures"]
HIST = "syscall_duration_histogram"

def is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)

lines = open(sys.argv[1]).read().splitlines()
if not lines:
    sys.exit("no JSON line on stdout")

total = samples = events = 0
for n, line in enumerate(lines, 1):
    try:
        s = json.loads(line)
    except ValueError as e:
        sys.exit(f"line {n} is not valid JSON ({e}): {line!r}")
    if not isinstance(s, dict):
        sys.exit(f"line {n} is not a JSON object: {line!r}")
    if "event" in s:
        events += 1
        continue
    samples += 1
    for k in INT_KEYS:
        if k not in s:
            sys.exit(f"line {n} lacks key {k!r}: {line!r}")
        if not is_int(s[k]):
            sys.exit(f"line {n}: {k} is not an integer: {line!r}")
    h = s.get(HIST)
    if not (isinstance(h, list) and len(h) == 5 and all(is_int(x) for x in h)):
        sys.exit(f"line {n}: {HIST} is not a list of 5 ints: {line!r}")
    total += s["syscall_count"]

if not samples:
    sys.exit(f"no Sample line ({events} event line(s) only)")
if total <= 0:
    sys.exit(f"total syscall_count is {total}, expected > 0")
print(f"{samples} sample(s), {events} event line(s), total syscall_count = {total}")
EOF

# observe [observer flags...]: starts a fresh producer (it serves one
# consumer), runs `observer [flags] -- md-unix-consumer` and checks the output.
observe() {
	local label="observer${*:+ $*} -- md-unix-consumer" status=0 producer_pid

	# The workloads open their input files relative to the variant directory.
	cd "$root/market-data/unix-sock"

	echo "== start producer"
	"$producer" >"$tmp/producer.log" 2>&1 &
	producer_pid=$!
	pids+=("$producer_pid")
	sleep 0.5 # the producer must be listening before the consumer connects

	echo "== $label"
	timeout 60 "${sudo[@]}" "$observer" "$@" -- "$consumer" >"$tmp/out.json" 2>"$tmp/observer.log" ||
		status=$?

	echo "-- observer stderr:"
	sed 's/^/   /' "$tmp/observer.log"
	echo "-- observer stdout ($(wc -l <"$tmp/out.json") lines, first 40):"
	head -n 40 "$tmp/out.json" | sed 's/^/   /'

	[ "$status" -ne 124 ] || fail "$label did not finish within 60 s"
	if [ "$status" -ne 0 ]; then
		[ ${#sudo[@]} -gt 0 ] && grep -qiE "password|authentication" "$tmp/observer.log" &&
			fail "'sudo -n $observer' was refused: passwordless sudo does not cover this path (run as root or add a sudoers rule)"
		fail "$label exited with status $status (see stderr above)"
	fi

	echo "== check output"
	python3 "$tmp/check.py" "$tmp/out.json" || fail "$label: output check failed (see above)"

	kill "$producer_pid" 2>/dev/null || true
	wait "$producer_pid" 2>/dev/null || true
}

observe
# A1 per-message event lines must never split a Sample line (#48).
observe --latency --breakdown

echo "SMOKE TEST PASSED"

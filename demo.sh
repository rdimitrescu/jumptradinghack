#!/bin/bash
# µblame in one command (about 1 minute):
#   1. the agent loop, live in the TUI: run 1 shows the noisy neighbour and the finding ->
#      the agent applies the fix -> run 2 shows 'nothing to fix' (q moves to the next screen)
#   2. the TUI replaying the recorded noisy-neighbour run, slowed down (press q to quit)
#   SPEED=0.0005 ./demo.sh   slower replay
#   3. the TUI replaying io-intensive in real time: the slow consumer (one fsync per message)
#   ./demo.sh --tui-only   skips step 1 (no root, no stress-ng needed)
set -euo pipefail
cd "$(dirname "$0")"
rec=results-final/scenarios/diagnose-neighbour-market-data-unix.json
[ -f "$rec" ] || rec=results/scenarios/diagnose-neighbour-market-data-unix.json

if [ "${1:-}" != --tui-only ]; then
	echo "== building (first time only takes a while)"
	bazel build //... >/dev/null 2>&1
	if ! sudo -n bazel-bin/observer/observer --help >/dev/null 2>&1 && [ "$(id -u)" -ne 0 ]; then
		echo "== the observer needs root: asking for the sudo password once"
		sudo -v
	fi
	echo
	echo "== 1. the agent loop: find, fix, verify"
	tools/agent_loop.py --tui || true
	echo
	printf "== 2. press Enter for the TUI replaying the noisy-neighbour run (q quits it) "
	read -r _ </dev/tty || true
fi
# The run lasted a few ms; replay it 1000x slower so the latency lines build up live.
python3 tools/tui.py "$rec" --replay --speed "${SPEED:-0.001}"

io=results-final/scenarios/diagnose-io-intensive-unix.json
if [ -f "$io" ]; then
	printf "\n== 3. press Enter for io-intensive: 10,000 messages queued behind one fsync each (q quits) "
	read -r _ </dev/tty || true
	# real time (~6 s): the latency saw-tooths as the socket buffer fills and drains
	python3 tools/tui.py "$io" --replay --speed 1
fi

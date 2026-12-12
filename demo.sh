#!/bin/bash
# µblame in one command (about 1 minute):
#   1. the agent loop, live: noisy neighbour on the consumer's core -> µblame finds it ->
#      the agent applies the fix -> µblame reruns and verifies it (~5 s)
#   2. the TUI on the recorded noisy-neighbour run (press q to quit)
#   ./demo.sh --tui-only   skips step 1 (no root, no stress-ng needed)
set -euo pipefail
cd "$(dirname "$0")"
rec=results-final/scenarios/neighbour-market-data-unix.json
[ -f "$rec" ] || rec=results/scenarios/neighbour-market-data-unix.json

if [ "${1:-}" != --tui-only ]; then
	echo "== building (first time only takes a while)"
	bazel build //... >/dev/null 2>&1
	if ! sudo -n bazel-bin/observer/observer --help >/dev/null 2>&1 && [ "$(id -u)" -ne 0 ]; then
		echo "== the observer needs root: asking for the sudo password once"
		sudo -v
	fi
	echo
	echo "== 1. the agent loop: find, fix, verify"
	tools/agent_loop.py || true
	echo
	read -r -p "== 2. press Enter for the TUI on the recorded run (q quits it) " _
fi
exec python3 tools/tui.py "$rec"

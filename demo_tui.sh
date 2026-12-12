#!/bin/bash
# µblame TUI demo: io-intensive, live. 10,000 market updates; the consumer writes and fsyncs
# every one, so it cannot keep up and the messages queue in the socket. You watch the latency
# of every message build up on screen (~6 s), and µblame's diagnosis appears when it ends.
#
#   ./demo_tui.sh             live (needs root for eBPF: asks for the sudo password once)
#   ./demo_tui.sh --replay    no root: replays a recording of the same run in real time
set -uo pipefail
cd "$(dirname "$0")" || exit 1
B="\033[1m"; R="\033[1;31m"; Y="\033[1;33m"; C="\033[1;36m"; D="\033[2m"; N="\033[0m"

printf "\n${C}%s${N}\n" "════════════════════════════════════════════════════════════════════════"
printf "${C}  µblame TUI · io-intensive: 10,000 messages, one fsync each${N}\n"
printf "${C}%s${N}\n\n" "════════════════════════════════════════════════════════════════════════"
printf "  The producer sends 10,000 price updates as fast as it can. The consumer writes each\n"
printf "  one to a file and fsyncs it, so it is ${B}slower than the feed${N}: the messages queue up.\n\n"
printf "  ${B}How to read the screen${N}\n"
printf "   ${B}top-left${N}     the line = latency of each message, live; the strip under it = why:\n"
printf "                ${Y}yellow${N} = waiting in the queue, ${R}red${N} = waiting for a CPU\n"
printf "   ${B}top-right${N}    p50 / p99, the WHY in %%, and a one-line verdict\n"
printf "   ${B}middle${N}       how the latencies are distributed, and who held the CPU\n"
printf "   ${B}bottom${N}       µblame's diagnosis when the run ends: the problem and the fix\n"
printf "   ${D}keys: space pause · t theme · 2 messages · 3 help · q quit${N}\n\n"
printf "  ${B}→ press Enter to start${N} "
read -r _ </dev/tty || true

if [ "${1:-}" = --replay ]; then
	exec python3 tools/tui.py results-final/scenarios/diagnose-io-intensive-unix.json --replay --speed 1
fi

bazel build //... >/dev/null 2>&1 || { echo "build failed: run bazel build //..." >&2; exit 1; }
OBS=$PWD/bazel-bin/observer/observer
SUDO=(sudo -n); [ "$(id -u)" -eq 0 ] && SUDO=()
if [ ${#SUDO[@]} -gt 0 ] && ! sudo -n "$OBS" --help >/dev/null 2>&1; then
	echo "µblame needs root for eBPF: asking for the sudo password once"
	sudo -v || exit 1
fi
cd io-intensive/unix-sock || exit 1
../../bazel-bin/io-intensive/io-unix-producer >/dev/null &
producer=$!
trap 'kill $producer 2>/dev/null' EXIT
sleep 0.5
"${SUDO[@]}" "$OBS" --tui -- ../../bazel-bin/io-intensive/io-unix-consumer

#!/bin/bash
# µblame agent demo, in four clear steps (about 2 minutes, press Enter / q to move on):
#
#   STEP 1  THE PROBLEM     µblame watches the consumer next to a noisy neighbour; the TUI
#                           shows the latency, and µblame prints what is wrong and the fix
#   STEP 2  THE AGENT FIXES the agent runs exactly the command µblame proposed
#   STEP 3  µBLAME AGAIN    same workload, observed again; the TUI shows the result
#   STEP 4  THE VERDICT     p99 before -> after, and whether anything is left to fix
#
#   DEMO_AUTO=1 ./demo_agent.sh   no pauses (prints the steps only)
set -uo pipefail
cd "$(dirname "$0")" || exit 1
ROOT=$PWD
CPU=${CPU:-$(($(nproc) - 1))}
TMP=$(mktemp -d)
B="\033[1m"; R="\033[1;31m"; G="\033[1;32m"; Y="\033[1;33m"; C="\033[1;36m"; N="\033[0m"
auto=${DEMO_AUTO:-}

banner() { # step title, colour
	printf "\n${2}%s${N}\n" "════════════════════════════════════════════════════════════════════════"
	printf "${2}  %s${N}\n" "$1"
	printf "${2}%s${N}\n" "════════════════════════════════════════════════════════════════════════"
}
pause() {
	[ -n "$auto" ] && return
	printf "\n  ${B}→ press Enter %s${N} " "$1"
	read -r _ </dev/tty || true
}
tui() { # file, speed
	[ -n "$auto" ] && return
	python3 tools/tui.py "$1" --replay --speed "$2"
}

if [ "${1:-}" = --tui-only ]; then
	banner "Replay: noisy neighbour (µblame names the culprit and the fix)" "$C"
	pause "to open the TUI (q closes it)"
	tui results-final/scenarios/diagnose-neighbour-market-data-unix.json 0.001
	banner "Replay: io-intensive (10,000 messages queued behind one fsync each)" "$C"
	pause "to open the TUI (q closes it)"
	tui results-final/scenarios/diagnose-io-intensive-unix.json 1
	exit 0
fi

command -v taskset >/dev/null || { echo "taskset is missing (package util-linux)" >&2; exit 1; }
bazel build //... >/dev/null 2>&1 || { echo "build failed: run bazel build //..." >&2; exit 1; }
OBS=$ROOT/bazel-bin/observer/observer
if [ "$(id -u)" -ne 0 ] && ! sudo -n "$OBS" --help >/dev/null 2>&1; then
	echo "µblame needs root for eBPF: asking for the sudo password once"
	sudo -v || exit 1
fi
SUDO=(sudo -n); [ "$(id -u)" -eq 0 ] && SUDO=()

stress_pid=
cleanup() {
	[ -n "$stress_pid" ] && kill -- -"$stress_pid" 2>/dev/null
	rm -rf "$TMP"
}
trap cleanup EXIT

observe() { # output file: one run of the market-data consumer pinned to $CPU, observed with --all
	(
		cd market-data/unix-sock || exit 1
		../../bazel-bin/market-data/md-unix-producer >/dev/null &
		p=$!
		sleep 0.5
		"${SUDO[@]}" "$OBS" --all -q -- taskset -c "$CPU" ../../bazel-bin/market-data/md-unix-consumer >"$1" 2>"$1.err"
		wait $p 2>/dev/null
	)
}

summary() { # json file -> prints p99 and the finding
	python3 - "$1" <<'EOF'
import json, sys
p99, finding = None, None
for line in open(sys.argv[1]):
    d = json.loads(line)
    if d.get("event") == "fix_ranking":
        p99 = d.get("p99_us")
    elif d.get("event") == "finding" and finding is None:
        finding = d
    elif "event" not in d and p99 is None and d.get("message_latency_us"):
        p99 = d["message_latency_us"].get("p99")
print(json.dumps({"p99": p99, "finding": finding}))
EOF
}

spin() { # message: shown while µblame runs
	printf "  ${C}µblame${N} %s " "$1"
}

# ─────────────────────────────────────────────────────────────── STEP 1
banner "1 · THE PROBLEM   a noisy neighbour shares the consumer's CPU $CPU" "$R"
echo "  ${NEIGHBOURS:-4} busy processes (the noisy neighbour) burn CPU $CPU; the market-data consumer runs on the same core."
if [ "$(nproc)" -lt 2 ]; then
	echo "  This machine has one CPU: there is no other core to move the neighbour to." >&2
	exit 1
fi
if command -v stress-ng >/dev/null && [ -z "${NO_STRESS_NG:-}" ]; then
	setsid stress-ng --cpu "${NEIGHBOURS:-4}" --taskset "$CPU" --timeout 300s --quiet >/dev/null 2>&1 &
else
	# no stress-ng: the same noisy neighbour from plain shell busy loops (works on any Linux)
	setsid sh -c 'n=$1; c=$2; i=0; while [ "$i" -lt "$n" ]; do taskset -c "$c" sh -c "while :; do :; done" & i=$((i + 1)); done; sleep 300' sh "${NEIGHBOURS:-4}" "$CPU" >/dev/null 2>&1 &
fi
stress_pid=$!
sleep 1
spin "is watching the consumer…"
for _ in 1 2 3 4 5 6 7 8; do
	observe "$TMP/before.json"
	python3 tools/demo_view.py has-finding "$TMP/before.json" && break
done
echo "done"
python3 tools/demo_view.py view "$TMP/before.json"
if ! grep -q '"event":"message"' "$TMP/before.json" 2>/dev/null && ! grep -q '"event": "message"' "$TMP/before.json" 2>/dev/null; then
	printf "\n  ${R}µblame recorded no messages: the observer did not run.${N}\n"
	sed 's/^/    /' "$TMP/before.json.err" 2>/dev/null | head -5
	printf "  Check: bazel build //...  ·  sudo works for bazel-bin/observer/observer  ·  run from the repo root.\n"
	exit 1
fi
if ! python3 tools/demo_view.py has-finding "$TMP/before.json"; then
	printf "\n  ${Y}The scheduler gave the consumer its CPU in time on every run, so there was nothing to fix.${N}\n"
	printf "  ${Y}Run ./demo_agent.sh again (or NEIGHBOURS=6 ./demo_agent.sh for a noisier neighbour).${N}\n"
	exit 0
fi
pause "to let the agent apply µblame's fix"

# ─────────────────────────────────────────────────────────────── STEP 2
banner "2 · THE AGENT FIXES IT   runs the command µblame proposed" "$Y"
echo "  The agent gets only µblame's finding and runs only allowlisted commands."
echo
for pid in $(pgrep -s "$stress_pid"); do
	printf "  ${Y}agent \$${N} ${B}taskset -a -cp 0-%d %s${N}\n" $((CPU - 1)) "$pid"
	taskset -a -cp "0-$((CPU - 1))" "$pid" >/dev/null
done
printf "  ${G}✓ the noisy neighbour moved off CPU %s${N}\n" "$CPU"
pause "to let µblame check the fix"

# ─────────────────────────────────────────────────────────────── STEP 3
banner "3 · µBLAME CHECKS   same workload, same CPU, observed again" "$C"
spin "is watching the consumer again…"
observe "$TMP/after.json"
echo "done"
python3 tools/demo_view.py view "$TMP/after.json" good
pause "for the verdict"

# ─────────────────────────────────────────────────────────────── STEP 4
banner "4 · THE VERDICT" "$G"
python3 tools/demo_view.py compare "$TMP/before.json" "$TMP/after.json"

if [ -z "$auto" ]; then
	printf "\n  ${B}How to read the µblame TUI${N}\n"
	printf "   ${B}top-left${N}     the line = latency of each message over time; the strip under it =\n"
	printf "                why: ${R}red${N} = waiting for a CPU, ${Y}yellow${N} = waiting in the queue\n"
	printf "   ${B}top-right${N}    p99 and the WHY in %%, with a one-line verdict\n"
	printf "   ${B}culprits${N}     who held the consumer's CPU and how much of the wait it explains\n"
	printf "   ${B}bottom-left${N}  µblame's diagnosis: the problem, the \$ fix command, the expected p99\n"
	while :; do
		printf "\n  Open a run in the TUI:  ${B}[b]${N} before the fix   ${B}[a]${N} after the fix   ${B}[Enter]${N} finish  "
		read -r choice </dev/tty || break
		case $choice in
		b | B) tui "$TMP/before.json" 0.001 ;;
		a | A) tui "$TMP/after.json" 0.001 ;;
		*) break ;;
		esac
	done
fi

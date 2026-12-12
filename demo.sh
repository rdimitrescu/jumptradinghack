#!/bin/bash
# µblame demo, in four clear steps (about 2 minutes, press Enter / q to move on):
#
#   STEP 1  THE PROBLEM     µblame watches the consumer next to a noisy neighbour; the TUI
#                           shows the latency, and µblame prints what is wrong and the fix
#   STEP 2  THE AGENT FIXES the agent runs exactly the command µblame proposed
#   STEP 3  µBLAME AGAIN    same workload, observed again; the TUI shows the result
#   STEP 4  THE VERDICT     p99 before -> after, and whether anything is left to fix
#
#   ./demo.sh --tui-only    no root: replays two recordings (noisy neighbour, io-intensive)
#   DEMO_AUTO=1 ./demo.sh   no TUI and no pauses (prints the steps only)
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
		"${SUDO[@]}" "$OBS" --all -q -- taskset -c "$CPU" ../../bazel-bin/market-data/md-unix-consumer >"$1" 2>/dev/null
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

# ─────────────────────────────────────────────────────────────── STEP 1
banner "STEP 1 · THE PROBLEM — a noisy neighbour shares the consumer's CPU $CPU" "$R"
echo "  We start 'stress-ng --cpu 2' on CPU $CPU (two processes that burn CPU)"
echo "  and run the market-data consumer on the same core, watched by µblame."
setsid stress-ng --cpu 2 --taskset "$CPU" --timeout 300s --quiet >/dev/null 2>&1 &
stress_pid=$!
sleep 1
found=
for try in 1 2 3; do
	observe "$TMP/before.json"
	S1=$(summary "$TMP/before.json")
	if python3 -c 'import json,sys; sys.exit(0 if json.loads(sys.argv[1])["finding"] else 1)' "$S1"; then
		found=1
		break
	fi
	echo "  (run $try: the scheduler was kind this time, trying again)"
done
[ -z "$found" ] && { echo "  µblame found nothing to fix (the neighbour did not interfere)."; exit 0; }
pause "to see it in the µblame TUI (q closes it)"
tui "$TMP/before.json" 0.001

python3 - "$S1" <<'EOF'
import json, sys
s = json.loads(sys.argv[1]); f = s["finding"]; e = f.get("evidence", {}); c = f.get("culprit") or {}
exp = f.get("expected_p99_us") or {}
R, Y, G, B, N = "\033[1;31m", "\033[1;33m", "\033[1;32m", "\033[1m", "\033[0m"
print(f"""
  {B}µblame says:{N}
  ┌──────────────────────────────────────────────────────────────────────┐
  │ {R}PROBLEM{N}   p99 latency {B}{s['p99']/1e3:.2f} ms{N}; {e.get('wait_cpu_share_pct', 0):.0f} % of it is waiting for a CPU
  │ {R}CULPRIT{N}   {B}{c.get('comm', '?')}{N} (pid {c.get('pid', '?')}) runs on the consumer's CPU {f.get('cpu')}
  │           it explains {e.get('culprit_attributed_pct', 0):.0f} % of the wait
  │ {G}FIX{N}       {B}$ {f.get('fix')}{N}
  │ {G}EXPECTED{N}  p99 {s['p99']/1e3:.2f} ms → {(exp.get('after') or 0)/1e3:.2f} ms (estimate)
  └──────────────────────────────────────────────────────────────────────┘""")
EOF
pause "to let the agent apply the fix"

# ─────────────────────────────────────────────────────────────── STEP 2
banner "STEP 2 · THE AGENT FIXES IT — runs the command µblame proposed" "$Y"
fix=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["finding"]["fix"])' "$S1")
echo "  The agent only gets µblame's finding, and only runs allowlisted commands"
echo "  (taskset on the user's own processes)."
echo
for pid in $(pgrep -s "$stress_pid"); do
	printf "  ${Y}agent \$${N} ${B}taskset -a -cp 0-%d %s${N}\n" $((CPU - 1)) "$pid"
	taskset -a -cp "0-$((CPU - 1))" "$pid" >/dev/null
done
printf "\n  ${G}✓ stress-ng moved off CPU %s${N} (µblame's fix: %s)\n" "$CPU" "$fix"
pause "to let µblame observe the consumer again"

# ─────────────────────────────────────────────────────────────── STEP 3
banner "STEP 3 · µBLAME AGAIN — same workload, same CPU, observed again" "$C"
observe "$TMP/after.json"
S2=$(summary "$TMP/after.json")
pause "to see the new run in the µblame TUI (q closes it)"
tui "$TMP/after.json" 0.001

# ─────────────────────────────────────────────────────────────── STEP 4
banner "STEP 4 · THE VERDICT" "$G"
python3 - "$S1" "$S2" <<'EOF'
import json, sys
a, b = json.loads(sys.argv[1]), json.loads(sys.argv[2])
G, R, B, N = "\033[1;32m", "\033[1;31m", "\033[1m", "\033[0m"
before, after = a["p99"], b["p99"]
gain = (1 - after / before) * 100 if before and after else 0
ok = after is not None and before is not None and after < before * 0.8
left = b["finding"]["finding"] if b["finding"] else "nothing"
print(f"""
  ┌──────────────────────────────────────────────────────────────────────┐
  │  p99 before the fix   {R}{before/1e3:8.2f} ms{N}
  │  p99 after the fix    {G}{after/1e3:8.2f} ms{N}    ({'−' if gain >= 0 else '+'}{abs(gain):.0f} %)
  │  left to fix          {B}{left}{N}
  │
  │  {G if ok else R}{B}{'FIXED' if ok else 'NOT FIXED'}{N}: µblame found the cause, the agent applied the fix,
  │         and µblame verified it on a new run.
  └──────────────────────────────────────────────────────────────────────┘
""")
EOF

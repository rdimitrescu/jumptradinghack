#!/bin/bash
# C (#11): what the observer costs the workload it watches.
#
# Usage: [FLAGS="..."] docs/scripts/overhead-bench.sh [RUNS]   (default 5)
#
# For io-intensive and market-data (unix-socket variant), runs the consumer
# RUNS times without the observer and RUNS times under it (launch mode,
# `observer $FLAGS -- consumer`), producer started first like ./run.sh.
# FLAGS defaults to every built feature: "--breakdown --cost" (A1, A2, C);
# FLAGS="" measures the plain required Sample. Prints a
# Markdown table with mean and standard deviation of the consumer's wall time.
#
# Timing: "without" is the consumer's run from exec to exit. "with" is
# measured from the observer's "Watching PID" line (the consumer is resumed
# right then) to its "PID ... exited." line, polled every 5 ms. BPF
# load/verify time before it is reported as "startup"; detaching the
# programs after it (a few hundred ms) is left out. The observer's Samples from the last
# "with" run of each workload are kept in $OUT (default /tmp/overhead-bench)
# to read the bpf_* keys.
#
# Root: as root the observer runs directly, otherwise through `sudo -n`
# (never prompts). If sudo -n is refused, only the "without" runs are done.

set -euo pipefail

runs=${1:-5}
read -r -a flags <<<"${FLAGS---breakdown --cost}"
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
out_dir=${OUT:-/tmp/overhead-bench}
mkdir -p "$out_dir"

bazel build //observer:observer //io-intensive/... //market-data/... >/dev/null 2>&1
bin=$(bazel info bazel-bin 2>/dev/null)
observer=$bin/observer/observer

sudo=()
[ "$(id -u)" -eq 0 ] || sudo=(sudo -n)
can_observe=1
if [ ${#sudo[@]} -gt 0 ] && ! sudo -n "$observer" --help >/dev/null 2>&1; then
	echo "note: 'sudo -n $observer' is refused here; skipping the runs with the observer" >&2
	can_observe=0
fi

pids=()
cleanup() {
	[ ${#pids[@]} -eq 0 ] || kill "${pids[@]}" 2>/dev/null || true
	wait 2>/dev/null || true
}
trap cleanup EXIT

now() { date +%s.%N; }

# The unix-socket workloads share /tmp/producer_consumer.sock, so a run by
# someone else on the machine would steal our connection: wait until no other
# producer is running.
start_producer() {
	local n=0
	while pgrep -f -- '-unix-producer' >/dev/null; do
		((++n % 50)) || echo "waiting for another unix-socket producer to exit" >&2
		sleep 0.1
	done
	"$1" >/dev/null 2>&1 &
	pids=("$!")
	sleep 0.5 # the producer must be listening before the consumer connects
}

# The consumer is done; give the producer 5 s to exit, then stop it.
stop_producer() {
	local n=0
	while kill -0 "${pids[0]}" 2>/dev/null && ((n++ < 50)); do
		sleep 0.1
	done
	kill "${pids[@]}" 2>/dev/null || true
	wait "${pids[@]}" 2>/dev/null || true
	pids=()
}

# run_without PRODUCER CONSUMER -> prints seconds
run_without() {
	local s e
	start_producer "$1"
	s=$(now)
	"$2" >/dev/null 2>&1
	e=$(now)
	stop_producer
	echo "$e - $s" | bc -l
}

# run_with PRODUCER CONSUMER SAMPLES_FILE -> prints "startup observed" seconds
run_with() {
	local t0 t1 t2 log obs
	log=$(mktemp)
	start_producer "$1"
	t0=$(now)
	"${sudo[@]}" "$observer" "${flags[@]}" -- "$2" >"$3" 2>"$log" &
	obs=$!
	until grep -q "Watching PID" "$log"; do
		kill -0 "$obs" 2>/dev/null || {
			cat "$log" >&2
			exit 1
		}
		sleep 0.005
	done
	t1=$(now)
	until grep -q "exited\." "$log"; do
		kill -0 "$obs" 2>/dev/null || break
		sleep 0.005
	done
	t2=$(now)
	wait "$obs"
	stop_producer
	rm -f "$log"
	echo "$(echo "$t1 - $t0" | bc -l) $(echo "$t2 - $t1" | bc -l)"
}

# stats < numbers -> "mean stddev median" (sample stddev, ms)
stats() {
	sort -g | awk '{ x[NR] = $1 * 1000; s += x[NR] } END {
		m = s / NR; for (i = 1; i <= NR; i++) v += (x[i] - m) ^ 2
		med = NR % 2 ? x[(NR + 1) / 2] : (x[NR / 2] + x[NR / 2 + 1]) / 2
		printf "%.1f %.1f %.1f\n", m, (NR > 1 ? sqrt(v / (NR - 1)) : 0), med }'
}

rows=()
for wl in io-intensive market-data; do
	case $wl in
	io-intensive) prefix=io ;;
	market-data) prefix=md ;;
	esac
	producer=$bin/$wl/$prefix-unix-producer
	consumer=$bin/$wl/$prefix-unix-consumer
	cd "$root/$wl/unix-sock" # workloads open their inputs relative to here

	without=()
	for ((i = 1; i <= runs; i++)); do
		without+=("$(run_without "$producer" "$consumer")")
		echo "$wl without #$i: ${without[-1]} s" >&2
	done
	read -r wm ws wd < <(printf '%s\n' "${without[@]}" | stats)

	if [ "$can_observe" -eq 1 ]; then
		startup=()
		with=()
		for ((i = 1; i <= runs; i++)); do
			read -r su ob < <(run_with "$producer" "$consumer" "$out_dir/$wl.json")
			startup+=("$su")
			with+=("$ob")
			echo "$wl with #$i: $ob s (startup $su s)" >&2
		done
		read -r hm hs hd < <(printf '%s\n' "${with[@]}" | stats)
		read -r sm ss _ < <(printf '%s\n' "${startup[@]}" | stats)
		ovh=$(echo "($hm - $wm) * 100 / $wm" | bc -l)
		ovd=$(echo "($hd - $wd) * 100 / $wd" | bc -l)
		rows+=("$(printf '| %s | %s ± %s | %s ± %s | %+.1f %% | %s / %s | %+.1f %% | %s ± %s |' \
			"$wl" "$wm" "$ws" "$hm" "$hs" "$ovh" "$wd" "$hd" "$ovd" "$sm" "$ss")")
	else
		rows+=("$(printf '| %s | %s ± %s | n/a | n/a | %s / n/a | n/a | n/a |' "$wl" "$wm" "$ws" "$wd")")
	fi
done

echo
echo "$runs runs each, unix-socket consumer, observer flags: '${flags[*]}'," \
	"mean ± stddev of wall time in ms"
echo
echo "| workload | without (mean ± sd) | with (mean ± sd) | overhead (mean) | median without / with | overhead (median) | observer startup |"
echo "| --- | --- | --- | --- | --- | --- | --- |"
printf '%s\n' "${rows[@]}"
if [ "$can_observe" -eq 1 ]; then
	echo
	echo "Samples of the last run with the observer: $out_dir/<workload>.json"
fi

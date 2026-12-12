#!/bin/bash
# Run every workload x IPC variant x role through run.sh, filling results/.
#
# Run as your normal user (NOT with sudo): run.sh calls sudo itself for the
# observer, and running bazel as root would create a second build cache.
#
#   docs/scripts/collect-results.sh            # all 18 runs
#   docs/scripts/collect-results.sh consumer   # only one role
#
# Each run is capped at RUN_TIMEOUT seconds (default 300): cpu-intensive/shm
# did not finish within 60 s when timed without the observer.

set -uo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
export PATH="$HOME/.local/bin:$PATH"

roles=(consumer producer)
[ $# -ge 1 ] && roles=("$@")

RUN_TIMEOUT=${RUN_TIMEOUT:-300}

# Ask for the password once, up front.
sudo -v || exit 1

# Preflight: the observer must load (BPF verifier), sample, and stop by
# itself when its target exits. Otherwise every run would silently produce
# an empty result file.
(cd "$root" && bazel build //... >/dev/null) || exit 1
sleep 2 &
pre=$(sudo "$root/bazel-bin/observer/observer" "$!" 2>/dev/null)
pre_rc=$?
if [ $pre_rc -ne 0 ] || [ -z "$pre" ]; then
	echo "Preflight failed (exit $pre_rc); run the observer by hand:" >&2
	echo "  sleep 5 & sudo $root/bazel-bin/observer/observer \$!" >&2
	exit 1
fi
echo "Preflight OK:"
echo "$pre"

failed=()
for workload in market-data cpu-intensive io-intensive; do
	for ipc in shm unix net; do
		for role in "${roles[@]}"; do
			echo "== $workload $ipc $role"
			# Keep the sudo timestamp fresh between long runs.
			sudo -v
			if ! timeout "$RUN_TIMEOUT" "$root/run.sh" \
				"$workload" "$ipc" "$role"; then
				failed+=("$workload-$ipc-$role")
			fi
			# A killed shm run leaves its object behind.
			rm -f /dev/shm/shm-cpu-int
		done
	done
done

echo
echo "Samples per result file:"
wc -l "$root"/results/*.json

if [ ${#failed[@]} -gt 0 ]; then
	echo "Failed runs: ${failed[*]}" >&2
	exit 1
fi

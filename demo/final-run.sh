#!/bin/bash
# The single final run (K, #43), after the 15:30 feature freeze, on one machine.
#
# Usage: demo/final-run.sh
#   1. all 18 combinations with ./run.sh (required Samples, launch mode) -> results/
#   2. the four interference scenarios (µblame --culprit)             -> results/scenarios/
#   3. the environment it ran on                                      -> results/ENVIRONMENT.md
#   4. bazel test + the smoke test, so the committed results match a green build
# Then commit results/ together with the exact commit it was built from.

set -uo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 1
bazel build //... >/dev/null 2>&1 || {
	echo "build failed" >&2
	exit 1
}
failed=()

for w in market-data cpu-intensive io-intensive; do
	for ipc in shm unix net; do
		for role in consumer producer; do
			echo "=== $w $ipc $role" >&2
			./run.sh "$w" "$ipc" "$role" || failed+=("$w-$ipc-$role")
		done
	done
done

for s in baseline neighbour quota memory; do
	scenarios/run.sh "$s" || failed+=("scenario-$s")
done

{
	echo "# Environment of the final run"
	echo
	echo "| Item | Value |"
	echo "| ---- | ----- |"
	echo "| Date | $(date -Iseconds) |"
	echo "| Commit | $(git rev-parse --short HEAD)$(git diff --quiet -- observer run.sh scenarios || echo ' (dirty)') |"
	echo "| Kernel | $(uname -r) |"
	echo "| CPU | $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2 | xargs) ($(nproc) CPUs) |"
	echo "| Clocksource | $(cat /sys/devices/system/clocksource/clocksource0/current_clocksource) |"
	echo "| libbpf | $(dpkg-query -W -f '${Version}' libbpf-dev 2>/dev/null || echo '?') |"
	echo "| stress-ng | $(stress-ng --version 2>/dev/null | awk '{print $3}') |"
} >results/ENVIRONMENT.md

bazel test //... 2>&1 | tail -1
docs/scripts/smoke-test.sh >/dev/null 2>&1 && echo "smoke test passed" || failed+=("smoke-test")

if [ ${#failed[@]} -gt 0 ]; then
	echo "FAILED: ${failed[*]}" >&2
	exit 1
fi
echo "Final run complete: results/ and results/ENVIRONMENT.md" >&2

#!/bin/bash
# Run every workload/IPC/role combination through run.sh.
# Usage: scripts/run-all.sh [workload...]
#   no arguments: market-data market-data-long cpu-intensive io-intensive
# Output: runs/<workload>-<ipc>-<role>.json (see run.sh; RESULTS_DIR
#         chooses another directory)

set -uo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"

workloads=("$@")
[ ${#workloads[@]} -gt 0 ] || workloads=(market-data market-data-long cpu-intensive io-intensive)

failed=()
for w in "${workloads[@]}"; do
	for ipc in shm unix net; do
		for role in consumer producer; do
			echo "== $w $ipc $role"
			if ! ./run.sh "$w" "$ipc" "$role"; then
				failed+=("$w-$ipc-$role")
			fi
			# let sockets and shared memory from the previous run go away
			sleep 1
		done
	done
done

if [ ${#failed[@]} -gt 0 ]; then
	echo "Failed: ${failed[*]}" >&2
	exit 1
fi

#!/bin/bash
# Usage: ./run.sh <workload> <ipc> [role]
#   workload: market-data | market-data-long | cpu-intensive | io-intensive
#   ipc:      shm | unix | net
#   role:     consumer (default) | producer | both
# Env:        OBSERVER_ARGS: extra observer options, e.g. "-i 200 -v"
#             RUN_NAME: name of the output file instead of
#               <workload>-<ipc>-<role> (scripts/scenario.sh sets it)
#             CONSUMER_CGROUP: cgroup v2 directory the consumer is moved
#               into as soon as it starts (to limit its CPU, for example)
# Output:     results/<workload>-<ipc>-<role>.json (one JSON object per line)

set -euo pipefail

usage() {
	echo "Usage: $0 <market-data|market-data-long|cpu-intensive|io-intensive> <shm|unix|net> [consumer|producer|both]" >&2
	exit 1
}

[ $# -ge 2 ] || usage
workload=$1
ipc=$2
role=${3:-consumer}

case $workload in
market-data) prefix=md ;;
market-data-long) prefix=mdl ;;
cpu-intensive) prefix=cpuint ;;
io-intensive) prefix=io ;;
*) usage ;;
esac

case $ipc in
shm) dir=shm ;;
unix) dir=unix-sock ;;
net) dir=net-sock ;;
*) usage ;;
esac

case $role in
consumer | producer | both) ;;
*) usage ;;
esac

sudo=sudo
[ "$(id -u)" -eq 0 ] && sudo=

root=$(cd "$(dirname "$0")" && pwd)
cd "$root"
bazel build //... >/dev/null

if [ "$workload" = market-data-long ] && [ ! -f market-data-long/updates.txt ]; then
	./market-data-long/gen-updates.sh
fi

bin=$root/bazel-bin
out=$root/results/${RUN_NAME:-$workload-$ipc-$role}.json
mkdir -p "$root/results"

pids=()
cleanup() {
	kill "${pids[@]}" 2>/dev/null || true
	wait 2>/dev/null || true
}
trap cleanup EXIT

# Workloads open their input files relative to the variant directory.
cd "$root/$workload/$dir"

"$bin/$workload/$prefix-$ipc-producer" >/dev/null &
producer=$!
pids+=("$producer")
sleep 0.5

"$bin/$workload/$prefix-$ipc-consumer" >/dev/null &
consumer=$!
pids+=("$consumer")
if [ -n "${CONSUMER_CGROUP:-}" ]; then
	echo "$consumer" | $sudo tee "$CONSUMER_CGROUP/cgroup.procs" >/dev/null
fi

case $role in
consumer) targets=("$consumer") ;;
producer) targets=("$producer") ;;
both) targets=("$producer" "$consumer") ;;
esac

# The observer stops by itself once every target has exited.
# shellcheck disable=SC2086 # OBSERVER_ARGS is a list of options
$sudo "$bin/observer/observer" ${OBSERVER_ARGS:-} "${targets[@]}" >"$out" &
pids+=("$!")

wait "$consumer" "$producer" || true
# Let the observer emit the last interval.
sleep 1.5

echo "Observer output: $out ($(grep -c '"event":"sample"' "$out" || true) samples)"

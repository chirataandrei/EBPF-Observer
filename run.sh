#!/bin/bash
# Usage: ./run.sh <workload> <ipc> [role]
#   workload: market-data | market-data-long | cpu-intensive | io-intensive |
#             scenarios (configurable through SC_* variables, see
#             scenarios/shared-libs/scenario.h; shm and unix only)
#   ipc:      shm | unix | net
#   role:     consumer (default) | producer | both
# Env:        OBSERVER_ARGS: extra observer options, e.g. "-i 200 -v"
#             RUN_NAME: name of the output file instead of
#               <workload>-<ipc>-<role> (scripts/scenario.sh sets it)
#             CONSUMER_CGROUP: cgroup v2 directory the consumer is moved
#               into as soon as it starts (to limit its CPU, for example)
#             SC_CONSUMERS: consumers to start (scenarios only, default 1)
# Output:     results/<workload>-<ipc>-<role>.json (one JSON object per line)

set -euo pipefail

usage() {
	echo "Usage: $0 <market-data|market-data-long|cpu-intensive|io-intensive|scenarios> <shm|unix|net> [consumer|producer|both]" >&2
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
scenarios) prefix=sc ;;
*) usage ;;
esac

nconsumers=1
if [ "$workload" = scenarios ]; then
	[ "$ipc" != net ] || usage
	nconsumers=${SC_CONSUMERS:-1}
fi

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

consumers=()
for ((i = 0; i < nconsumers; i++)); do
	"$bin/$workload/$prefix-$ipc-consumer" >/dev/null &
	consumers+=("$!")
	if [ -n "${CONSUMER_CGROUP:-}" ]; then
		echo "$!" | $sudo tee "$CONSUMER_CGROUP/cgroup.procs" >/dev/null
	fi
done
pids+=("${consumers[@]}")

case $role in
consumer) targets=("${consumers[@]}") ;;
producer) targets=("$producer") ;;
both) targets=("$producer" "${consumers[@]}") ;;
esac

# The observer stops by itself once every target has exited.
# shellcheck disable=SC2086 # OBSERVER_ARGS is a list of options
$sudo "$bin/observer/observer" ${OBSERVER_ARGS:-} "${targets[@]}" >"$out" &
pids+=("$!")

wait "${consumers[@]}" "$producer" || true
# Let the observer emit the last interval.
sleep 1.5

echo "Observer output: $out ($(grep -c '"event":"sample"' "$out" || true) samples)"

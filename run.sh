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
#             SC_APP=1: also collect application metrics (scenarios only):
#               adds --app for the producer and the consumer binary
#             WORKLOAD_BIN: directory of the workload binaries, if not the
#               ones Bazel built (bazel-bin/<workload>)
#             RESULTS_DIR: directory of the output file instead of runs/
# Output:     runs/<workload>-<ipc>-<role>.json (one JSON object per line)
#             results/ holds the runs the report was written from; a new
#             run never overwrites them unless RESULTS_DIR=results is set
#             exits with 1 if the observer collected no samples
#
# An observed process starts stopped and goes on once the observer is
# attached, so the file covers it from its first instruction to its exit.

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
wbin=${WORKLOAD_BIN:-$bin/$workload}
app_args=()
if [ "$workload" = scenarios ] && [ "${SC_APP:-0}" = 1 ]; then
	app_args=(--app "$wbin/$prefix-$ipc-producer" --app "$wbin/$prefix-$ipc-consumer")
fi
results=${RESULTS_DIR:-$root/runs}
out=$results/${RUN_NAME:-$workload-$ipc-$role}.json
mkdir -p "$results"

pids=()
cleanup() {
	kill "${pids[@]}" 2>/dev/null || true
	# A consumer that is still stopped only sees the signal once it runs.
	kill -CONT "${pids[@]}" 2>/dev/null || true
	wait 2>/dev/null || true
}
trap cleanup EXIT

# shellcheck disable=SC2086 # OBSERVER_ARGS is a list of options
start_observer() {
	$sudo "$bin/observer/observer" ${OBSERVER_ARGS:-} "${app_args[@]}" "$@" >"$out" &
	pids+=("$!")
	# Its first line (meta) is written once it is attached.
	for _ in $(seq 250); do
		[ -s "$out" ] && break
		sleep 0.02
	done
}

# Start "$@" stopped, before its exec: it goes on at SIGCONT, once the
# observer is attached, and is then observed from its first instruction.
# A short workload would otherwise be over before the observer is attached
# (market-data takes a few ms).
start_stopped() {
	(
		kill -STOP "$BASHPID"
		exec "$@"
	) >/dev/null &
}

wait_stopped() {
	local pid state

	for pid in "$@"; do
		for _ in $(seq 100); do
			# the state letter follows the name in /proc/PID/stat
			state=$(sed 's/.*) \(.\).*/\1/' "/proc/$pid/stat" 2>/dev/null)
			[ "$state" = T ] && break
			sleep 0.02
		done
	done
}

# Workloads open their input files relative to the variant directory.
cd "$root/$workload/$dir"

# Only the processes that are observed start stopped.
if [ "$role" = consumer ]; then
	"$wbin/$prefix-$ipc-producer" >/dev/null &
else
	start_stopped "$wbin/$prefix-$ipc-producer"
fi
producer=$!
pids+=("$producer")

if [ "$role" = producer ]; then
	wait_stopped "$producer"
	start_observer "$producer"
	kill -CONT "$producer"
fi
[ "$role" = both ] || sleep 0.5

consumers=()
for ((i = 0; i < nconsumers; i++)); do
	if [ "$role" = producer ]; then
		"$wbin/$prefix-$ipc-consumer" >/dev/null &
	else
		start_stopped "$wbin/$prefix-$ipc-consumer"
	fi
	consumers+=("$!")
	if [ -n "${CONSUMER_CGROUP:-}" ]; then
		echo "$!" | $sudo tee "$CONSUMER_CGROUP/cgroup.procs" >/dev/null
	fi
done
pids+=("${consumers[@]}")

case $role in
consumer)
	wait_stopped "${consumers[@]}"
	start_observer "${consumers[@]}"
	;;
both)
	wait_stopped "$producer" "${consumers[@]}"
	start_observer "$producer" "${consumers[@]}"
	# The producer has to be ready before a consumer looks for it.
	kill -CONT "$producer"
	sleep 0.5
	;;
esac
[ "$role" = producer ] || kill -CONT "${consumers[@]}"

# The observer stops by itself once every target has exited.
wait "${consumers[@]}" "$producer" || true
# Let the observer emit the last interval.
sleep 1.5

samples=$(grep -c '"event":"sample"' "$out" || true)
echo "Observer output: $out ($samples samples)"
if [ "$samples" -eq 0 ]; then
	echo "$0: the observer collected no samples" >&2
	exit 1
fi

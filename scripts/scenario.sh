#!/bin/bash
# Run a workload under a disturbance and observe it with run.sh. The
# workloads themselves are not changed: the disturbance comes from outside.
#
# Usage: scripts/scenario.sh <scenario> [ipc] [role]
#   scenario:
#     baseline       the workload alone, to compare the others against
#     cpu-load       stress-ng keeps every CPU busy while it runs
#     slow-consumer  the consumer gets only a share of one CPU
#                    (cgroup v2 cpu.max)
#     burst          the scenarios workload sending in bursts: SC_BURST
#                    messages, then a pause of SC_PAUSE_US; sampled every
#                    100 ms so the bursts show
#     multi-consumer the scenarios workload with SC_CONSUMERS consumers
#   ipc:   shm | unix | net (default unix)
#   role:  consumer | producer | both (default both)
# Env:     SCENARIO_WORKLOAD  workload of the first three (default
#                             market-data-long)
#          STRESS_CPUS        stress-ng workers of cpu-load (default: nproc)
#          CPU_QUOTA          slow-consumer: percent of one CPU (default 20)
#          SC_*               parameters of the scenarios workload (see
#                             scenarios/shared-libs/scenario.h); each
#                             scenario has its own defaults
#          OBSERVER_ARGS      extra observer options, as for run.sh
# Output:  results/scenario-<scenario>-<ipc>-<role>.json

set -euo pipefail

usage() {
	sed -n '2,/^$/s/^# \{0,1\}//p' "$0" >&2
	exit 1
}

die() {
	echo "scenario.sh: $*" >&2
	exit 1
}

[ $# -ge 1 ] || usage
scenario=$1
ipc=${2:-unix}
role=${3:-both}
workload=${SCENARIO_WORKLOAD:-market-data-long}

sudo=sudo
[ "$(id -u)" -eq 0 ] && sudo=

root=$(cd "$(dirname "$0")/.." && pwd)
cgroot=/sys/fs/cgroup

stress_pid=
cgroup=
cpu_enabled=
cleanup() {
	if [ -n "$stress_pid" ]; then
		kill "$stress_pid" 2>/dev/null || true
		wait "$stress_pid" 2>/dev/null || true
	fi
	if [ -n "$cgroup" ]; then
		# Empty only once the kernel has let go of the consumer.
		for _ in 1 2 3 4 5; do
			$sudo rmdir "$cgroup" 2>/dev/null && break
			sleep 0.2
		done
	fi
	if [ -n "$cpu_enabled" ]; then
		echo -cpu | $sudo tee $cgroot/cgroup.subtree_control \
			>/dev/null 2>&1 || true
	fi
}
trap cleanup EXIT

# stress-ng workers at 100% on every CPU: the workload has to wait its turn.
start_stress() {
	command -v stress-ng >/dev/null ||
		die "stress-ng not found (sudo apt install stress-ng)"
	stress-ng --cpu "${STRESS_CPUS:-$(nproc)}" --quiet &
	stress_pid=$!
	# Let every worker get going before the workload starts.
	sleep 1
}

# A cgroup whose members may use $1 percent of one CPU: the kernel takes
# the CPU away once the quota of a period is used up.
make_cgroup() {
	local quota=$1 period=100000

	[ -f $cgroot/cgroup.controllers ] ||
		die "cgroup v2 is not mounted at $cgroot"
	cgroup=$cgroot/observer-scenario-$$
	$sudo mkdir "$cgroup"
	if [ ! -f "$cgroup/cpu.max" ]; then
		echo +cpu | $sudo tee $cgroot/cgroup.subtree_control \
			>/dev/null || true
		cpu_enabled=1
	fi
	[ -f "$cgroup/cpu.max" ] ||
		die "cannot enable the cpu controller for $cgroup"
	# Under a parent that holds processes itself (inside a container)
	# the new group can only take members as a threaded one.
	if [ "$(cat "$cgroup/cgroup.type")" = "domain invalid" ]; then
		echo threaded | $sudo tee "$cgroup/cgroup.type" >/dev/null
	fi
	echo "$((quota * period / 100)) $period" |
		$sudo tee "$cgroup/cpu.max" >/dev/null
}

case $scenario in
baseline) ;;
cpu-load)
	start_stress
	;;
slow-consumer)
	make_cgroup "${CPU_QUOTA:-20}"
	export CONSUMER_CGROUP=$cgroup
	;;
burst)
	workload=scenarios
	export SC_MESSAGES=${SC_MESSAGES:-2000000}
	export SC_BURST=${SC_BURST:-50000}
	export SC_PAUSE_US=${SC_PAUSE_US:-250000}
	export OBSERVER_ARGS=${OBSERVER_ARGS:--i 100}
	;;
multi-consumer)
	workload=scenarios
	export SC_CONSUMERS=${SC_CONSUMERS:-3}
	;;
*) usage ;;
esac

RUN_NAME=scenario-$scenario-$ipc-$role "$root/run.sh" "$workload" "$ipc" "$role"

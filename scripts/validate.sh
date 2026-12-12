#!/bin/bash
# End-to-end check of the observer on this machine: build, formatting, the
# validation scripts and one observed run of every workload. Meant for a
# new machine (the course VM): one command says what works there.
#
# Usage: scripts/validate.sh
# Env:   APP_BIN       directory of the sc-* binaries for validate-app.py
#                      (default bazel-bin/scenarios; they must be built for
#                      the kernel's architecture)
#        VALIDATE_DIR  directory on a local disk for the memory and I/O
#                      tests (default /var/tmp)
#        VALIDATE_SLEEP_MS and VALIDATE_DELAY_US select test timings
#        (defaults 10 and 1000, e.g. 250 and 5000 under software emulation).
# Output: one line per step (ok, FAILED or skipped) and the directory that
#         holds the output of every step; exits with 1 if a step failed.
#         results/ is not touched: the observed runs go to that directory.

set -uo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 1

sudo=sudo
[ "$(id -u)" -eq 0 ] && sudo=

out=$(mktemp -d "${TMPDIR:-/tmp}/observer-validate.XXXXXX")
failed=0

# step NAME COMMAND...: run it, keep its output, say how it went.
step() {
	local name=$1 log

	shift
	log=$out/$name.log
	if "$@" >"$log" 2>&1; then
		echo "ok       $name"
	else
		echo "FAILED   $name (see $log)"
		failed=1
	fi
}

skip() {
	echo "skipped  $1: $2"
}

check_format() {
	# shellcheck disable=SC2046 # a list of files
	clang-format --dry-run --Werror observer/*.c observer/*.h \
		testloads/*.c testloads/*.h \
		$(find scenarios -name '*.c' -o -name '*.h')
}

# Every observed process has samples, nothing was lost and, unless the
# workload makes no system calls at all, some were counted.
check_run() {
	python3 - "$1" "$2" "$3" <<'EOF'
import json
import sys

path, nproc, need_syscalls = sys.argv[1], int(sys.argv[2]), sys.argv[3] == "1"
lines = [json.loads(line) for line in open(path)]
assert lines and lines[0].get("event") == "meta", "no meta line"
samples = [d for d in lines if d.get("event") == "sample"]
pids = {d["pid"] for d in samples}
assert len(pids) == nproc, f"samples for {len(pids)} processes, not {nproc}"
assert sum(d["dropped_events"] for d in samples) == 0, "dropped events"
for pid in pids:
    total = sum(d["syscall_count"] for d in samples if d["pid"] == pid)
    assert total > 0 or not need_syscalls, f"PID {pid}: no syscalls"
print(f"{path}: {len(samples)} samples, {len(pids)} processes")
EOF
}

observed_run() {
	local workload=$1 ipc=$2 role=$3 nproc=$4 need=$5

	RESULTS_DIR=$out/results ./run.sh "$workload" "$ipc" "$role" &&
		check_run "$out/results/$workload-$ipc-$role.json" "$nproc" "$need"
}

step build bazel build //...

if command -v clang-format >/dev/null; then
	step format check_format
else
	skip format "clang-format is not installed"
fi

step validate-sched $sudo scripts/validate-sched.py 4 "${VALIDATE_SLEEP_MS:-10}"
step validate-mem-io $sudo scripts/validate-mem-io.py "${VALIDATE_DIR:-/var/tmp}"

app_bin=${APP_BIN:-bazel-bin/scenarios}
$sudo scripts/validate-app.py "$app_bin" "${VALIDATE_DELAY_US:-1000}" >"$out/validate-app.log" 2>&1
case $? in
0) echo "ok       validate-app" ;;
*)
	if grep -q "under emulation" "$out/validate-app.log"; then
		skip validate-app "$app_bin is not built for this kernel (set APP_BIN)"
	else
		echo "FAILED   validate-app (see $out/validate-app.log)"
		failed=1
	fi
	;;
esac

# One run of every workload; cpu-intensive over shm makes no system calls.
step run-market-data observed_run market-data unix both 2 1
step run-market-data-long observed_run market-data-long shm both 2 1
step run-cpu-intensive observed_run cpu-intensive net consumer 1 1
step run-io-intensive observed_run io-intensive unix producer 1 1
step run-scenarios observed_run scenarios unix both 2 1

step summarize scripts/summarize.py "$out/results"
if python3 -c 'import matplotlib' 2>/dev/null; then
	step plot scripts/plot.py "$out/results" -o "$out/plots"
else
	skip plot "python3-matplotlib is not installed"
fi

echo "Output of every step: $out"
exit $failed

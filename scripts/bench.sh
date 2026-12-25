#!/usr/bin/env bash
# Build Release, run every benchmark and lab, save the raw output.
# Usage: scripts/bench.sh [name-filter]     e.g. scripts/bench.sh lab0
# Env:   BUILD_DIR (default build-bench), CPU_A / CPU_B = cores to pin to (1, 2)
# Close other programs first: a busy machine mostly shows up in p99 and max.
set -euo pipefail
cd "$(dirname "$0")/.."

build=${BUILD_DIR:-build-bench}
cpu_a=${CPU_A:-1}
cpu_b=${CPU_B:-2}
filter=${1:-}
out=scripts/numbers

cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DLE_WERROR=ON
targets=()
for src in bench/*.cpp labs/*.cpp; do
    name=$(basename "$src" .cpp)
    [[ "$name" == *"$filter"* ]] && targets+=("$name")
done
if [ ${#targets[@]} -eq 0 ]; then
    echo "nothing matches '$filter'" >&2
    exit 1
fi
cmake --build "$build" -j "$(nproc)" --target "${targets[@]}"

mkdir -p "$out"
for name in "${targets[@]}"; do
    case $name in
        bench_queue | lab02* | lab06*) args=("$cpu_a" "$cpu_b") ;;
        *) args=("$cpu_a") ;;  # single-threaded (labs without options ignore it)
    esac
    echo; echo "### $name ${args[*]}"
    # taskset pins the labs that do not pin themselves; two-thread programs
    # move their second thread to CPU_B on their own.
    taskset -c "$cpu_a" "$(find "$build/bench" "$build/labs" -type f -name "$name")" "${args[@]}" |
        tee "$out/$name.txt"
done
echo; echo "Raw output saved in $out/"

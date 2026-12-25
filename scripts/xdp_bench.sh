#!/usr/bin/env bash
# Compare a busy-polled UDP socket with AF_XDP on a private veth network.
# Usage: sudo scripts/xdp_bench.sh [repeats]          default 5
# Env:   BUILD_DIR (default build-bench), CPU_A = receiver core, CPU_B = sender core (1, 2)
#
# The program makes two unnamed network namespaces and a veth pair inside them.
# The kernel removes both when the program ends, even after a crash or Ctrl-C.
# So there is nothing to clean up, and the real network cards are never touched.
set -euo pipefail
cd "$(dirname "$0")/.."

if [ "$(id -u)" -ne 0 ]; then
    echo "needs root: network namespaces, BPF and AF_XDP sockets" >&2
    exit 1
fi
build=${BUILD_DIR:-build-bench}
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DLE_WERROR=ON
cmake --build "$build" -j "$(nproc)" --target bench_receive
mkdir -p scripts/numbers
"$build/bench/bench_receive" "${CPU_A:-1}" "${CPU_B:-2}" "${1:-5}" |
    tee scripts/numbers/bench_receive.txt

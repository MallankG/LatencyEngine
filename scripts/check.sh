#!/usr/bin/env bash
# Run before pushing: every test in release, under ASan+UBSan, and under TSan.
# Usage: scripts/check.sh            (set CXX=clang++ to use clang)
set -euo pipefail
cd "$(dirname "$0")/.."

# UBSan only prints by default. This makes a finding fail the test.
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

compiler=$(basename "${CXX:-default}")
generator=()
if command -v ninja >/dev/null; then generator=(-G Ninja); fi

# TSan cannot start on kernels that randomize addresses a lot, so turn that
# randomization off for our own processes where we are allowed to.
no_aslr=()
if setarch -R true 2>/dev/null; then no_aslr=(setarch -R); fi

run() {  # run <name> <build type> <sanitizers>
    local dir="build-check-$compiler-$1"
    echo "=== $1"
    cmake -S . -B "$dir" "${generator[@]}" -DCMAKE_BUILD_TYPE="$2" -DLE_SANITIZE="$3" \
        -DLE_NATIVE=OFF -DLE_WERROR=ON >/dev/null
    "${no_aslr[@]}" cmake --build "$dir" --parallel "$(nproc)"
    "${no_aslr[@]}" ctest --test-dir "$dir" --output-on-failure
}

run release Release ""
run asan RelWithDebInfo address,undefined
run tsan RelWithDebInfo thread
echo "=== all checks passed"

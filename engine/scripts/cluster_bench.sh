#!/usr/bin/env bash
# Order to reply with one exchange and with a cluster of three, on this machine.
# All copies are here, so "the network" is only the kernel. DELAY_US adds a one-way
# delay between the copies, as if they were in different places.
#
#   scripts/cluster_bench.sh [build dir]       default: build
#   RUNS=3 RATE=5000 SECONDS_TO_RUN=4 DELAY_US="0 25 250" scripts/cluster_bench.sh
set -euo pipefail
cd "$(dirname "$0")/.."

build=${1:-build}
runs=${RUNS:-3}
rate=${RATE:-5000}
seconds=${SECONDS_TO_RUN:-4}
out=$(mktemp -d)
pids=()
stop() {
    [[ ${#pids[@]} == 0 ]] || kill -INT "${pids[@]}" 2>/dev/null || true
    wait || true
    pids=()
    rm -f "$out"/*.journal
}
trap 'stop; rm -rf "$out"' EXIT

peers=127.0.0.1:31080,127.0.0.1:31081,127.0.0.1:31082
orders=127.0.0.1:31090,127.0.0.1:31091,127.0.0.1:31092

measure() { # name, address
    for _ in $(seq 100); do
        grep -qs "orders on tcp" "$out"/copy0.log && { [[ $2 != "$orders" ]] || grep -qs " leads in term" "$out"/copy?.log; } && break
        sleep 0.1
    done
    "$build/apps/le_loadgen" --tcp="$2" --rate="$rate" --seconds="$seconds" --cpu=0 >"$out/load.log" 2>&1 ||
        { cat "$out"/*.log; exit 1; }
    printf '%-34s %s\n' "$1" "$(grep "reply received" "$out/load.log" | sed 's/.*received//')"
}
cluster() { # name, further options
    local name=$1 n
    shift
    rm -f "$out"/copy?.log
    for n in 0 1 2; do
        "$build/apps/le_exchange" --cluster=$peers --node=$n --new-cluster=1 --journal="$out/$n.journal" \
            --tcp=127.0.0.1:3109$n --retransmit=127.0.0.1:3107$n --io-cpu=$((n + 1)) "$@" >"$out/copy$n.log" 2>&1 &
        pids+=($!)
    done
    measure "$name" "$orders"
    stop
}
single() { # name, further options
    local name=$1
    shift
    rm -f "$out"/copy?.log
    "$build/apps/le_exchange" --tcp=127.0.0.1:31090 --retransmit=127.0.0.1:31070 --io-cpu=1 --match-cpu=2 "$@" \
        >"$out/copy0.log" 2>&1 &
    pids+=($!)
    measure "$name" 127.0.0.1:31090
    stop
}

echo "$rate orders/s for $seconds s, order sent -> reply received, in ns"
printf '%-34s %10s %9s %9s %9s %9s %11s\n' "" samples p50 p90 p99 p99.9 max
for _ in $(seq "$runs"); do
    single "one exchange, journal" --journal="$out/one.journal"
    cluster "cluster, not waiting for disks" --wait-for-disk=0
    cluster "cluster, waiting for disks" --wait-for-disk=1
    for d in ${DELAY_US:-}; do cluster "cluster, $d us between copies" --peer-delay-us="$d"; done
done

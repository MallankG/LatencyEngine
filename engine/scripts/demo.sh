#!/usr/bin/env bash
# Runs the whole system on this machine for a few seconds: exchange, market
# maker and random traders. After the load it tries the tools: a second trader
# that joins late with a snapshot, and the market operator. Then it replays the
# journal to check the result.
#
#   scripts/demo.sh [build dir]        default: build
#   TOOLS=0 skips the late trader and the operator. Use it to compare "retransmit"
#   numbers: the snapshot service asks for the whole past when it starts.
#   RATE=20000 SECONDS_TO_RUN=5 DROP_A=50 DROP_B=70 scripts/demo.sh
set -euo pipefail
cd "$(dirname "$0")/.."

build=${1:-build}
rate=${RATE:-20000}
seconds=${SECONDS_TO_RUN:-5}
for app in le_exchange le_trader le_loadgen le_journal_replay le_snapshot le_admin; do
    [[ -x $build/apps/$app ]] || {
        echo "missing $build/apps/$app. Build first: cmake -S . -B $build && cmake --build $build" >&2
        exit 1
    }
done

out=$(mktemp -d)
exchange= trader= loadgen= snapshot=
# Stop only what this script started, also after Ctrl-C or an error.
cleanup() {
    for pid in $loadgen $trader $snapshot $exchange; do kill -INT "$pid" 2>/dev/null || true; done
    wait || true
    rm -rf "$out"
}
trap cleanup EXIT

# Fresh random secrets, readable only by us and deleted at exit. Every program
# gets a file with only the accounts it needs; the exchange gets all of them.
umask 077
account() { echo "$1 $2 $(od -An -N16 -tx1 /dev/urandom | tr -d ' \n') ${3:-}"; }
account 1 maker >"$out/maker.txt"
account 2 latecomer >"$out/late.txt"
account 9 floor operator >"$out/floor.txt"
for i in 100 101 102 103; do account $i "random$i"; done >"$out/random.txt"
cat "$out"/{maker,late,floor,random}.txt >"$out/accounts.txt"

# Each busy thread gets a core of its own if there are enough. Two spinning
# threads on one core take turns in slices of milliseconds, which ruins latency.
pin_exchange=() pin_trader=() pin_loadgen=()
if [[ $(nproc) -ge 4 ]]; then
    pin_exchange=(--io-cpu=1 --match-cpu=2) pin_trader=(--cpu=3) pin_loadgen=(--cpu=0)
fi

echo "exchange + market maker + random traders: $rate orders/s for $seconds s"
"$build/apps/le_exchange" --journal="$out/day.journal" --accounts="$out/accounts.txt" --drop-a="${DROP_A:-50}" \
    --drop-b="${DROP_B:-70}" "${pin_exchange[@]}" >"$out/exchange.log" 2>&1 &
exchange=$!
for _ in $(seq 50); do
    grep -q "orders on tcp" "$out/exchange.log" && break
    kill -0 "$exchange" 2>/dev/null || { cat "$out/exchange.log"; exit 1; }
    sleep 0.1
done
"$build/apps/le_trader" --account=1 --accounts="$out/maker.txt" "${pin_trader[@]}" >"$out/trader.log" 2>&1 &
trader=$!
sleep 0.3

"$build/apps/le_loadgen" --rate="$rate" --seconds="$seconds" --linger=60 --account=100 \
    --accounts="$out/random.txt" "${pin_loadgen[@]}" \
    >"$out/loadgen.log" 2>&1 &
loadgen=$!
status=0
# The random traders stay connected after their last order. Disconnecting would
# cancel everything, and an empty book is a poor test for the replay below.
until grep -qs "later than planned" "$out/loadgen.log"; do
    kill -0 "$loadgen" 2>/dev/null || { cat "$out/loadgen.log"; exit 1; }
    sleep 0.1
done
kill -INT "$trader" 2>/dev/null || true
wait "$trader" || status=1
trader=

if [[ ${TOOLS:-1} == 1 ]]; then
# Late joiner. It may not hold any shares, so it only watches. The service starts
# this late only to keep it away from the measurement above.
"$build/apps/le_snapshot" >"$out/snapshot.log" 2>&1 &
snapshot=$!
sleep 0.5
"$build/apps/le_trader" --account=2 --accounts="$out/late.txt" --snapshot=127.0.0.1:31004 \
    --max-position=0 --seconds=1 >"$out/late.log" 2>&1 || status=1
grep -q "joined with a snapshot of [1-9]" "$out/late.log" || status=1
for what in auction-start uncross; do
    "$build/apps/le_admin" "$what" MSFT --account=9 --accounts="$out/floor.txt" || true
done >"$out/admin.log" 2>&1
kill -INT "$snapshot" 2>/dev/null || true
wait "$snapshot" || status=1
snapshot=
fi

kill -INT "$exchange" 2>/dev/null || true
wait "$exchange" || status=1
exchange=
wait "$loadgen" || status=1
loadgen=

cat "$out/loadgen.log" "$out/trader.log" "$out/exchange.log"
if [[ ${TOOLS:-1} == 1 ]]; then
cat "$out/snapshot.log"
echo
echo "--- a trader that joined late ---"
grep -E "joined|feed:|STOPPED|error" "$out/late.log" || cat "$out/late.log"
echo
echo "--- market operator, on MSFT ---"
cat "$out/admin.log"
fi
echo
echo "--- journal replay (hash must equal the exchange's state hash) ---"
"$build/apps/le_journal_replay" --journal="$out/day.journal" | tee "$out/replay.log" || status=1
live=$(sed -n 's/.*state hash \([0-9a-f]*\).*/\1/p' "$out/exchange.log")
if [[ -n $live ]] && grep -q "run 1: hash $live" "$out/replay.log"; then
    echo "replay matches the live exchange"
else
    echo "REPLAY DOES NOT MATCH" >&2
    status=1
fi
exit $status

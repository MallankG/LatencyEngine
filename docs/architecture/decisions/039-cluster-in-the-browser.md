# 039: Three exchanges in the browser

## Problem

"The exchange survives a dead machine" is easy to say. A visitor should be able to switch one off and watch. But the page has no server ([030](030-browser-version.md)), and a real election is over in a fifth of a second.

## Options

| Option | Good | Bad |
|---|---|---|
| Record a real run and play it back | Real programs | The visitor can only watch |
| An animation in JavaScript | Quick to build | Shows what we believe, not what the code does |
| Three workers, one for each exchange | Looks like three machines | Messages between workers take as long as the browser likes. Nothing can be slowed down or repeated |
| **All three in one worker, in made-up time** | The real code, slow enough to see, and the same seed gives the same run | The network is made up |

## Choice

The last one. [cluster_demo.hpp](../../../engine/include/le/demo/cluster_demo.hpp) puts three `ClusterNode` objects around a made-up network. It is the same class that `le_exchange --cluster` runs, with the same Raft code and the same numbered orders. The visitor's orders go through the same `ClientSession` as those of a real client.

What is changed is the speed. A message between two exchanges takes 0.18 seconds, and an exchange waits 1.5 to 3 seconds before it asks for votes. The panel says that it is slowed down.

- **The squares on the lines are real messages**: orders for the journal, confirmations and votes. Each one is drawn where it is at that moment.
- **"Book compared" is a real comparison.** The page compares the books of two exchanges whenever both have applied the same number of entries.
- **"Orders that counted twice" is counted**, not written there. The page counts the answers to each of the visitor's orders.
- Switching off throws away the memory of that exchange. Its made-up disk stays.

## Why

Agreement between machines was built without clocks and sockets so that it can be tested ([033](033-simulated-cluster.md)). The same property lets it run in a browser. Nothing in Raft or in the exchange had to change.

## What it costs us

- `engine.wasm` grew from 176 to 272 KB.
- The page shows only one way to fail: a machine that is off. Cut cables, lost messages and power failures are in the tests, not here.
- No time on this page says anything about real speed. That is in the [benchmarks](../../BENCHMARKS.md).

## When it would be the wrong choice

If visitors should trade with each other, or if somebody wants to see the real network. Then three real servers are needed.

## How to check it

`ClusterDemo.*` switches exchanges on and off at random while orders arrive, and compares all books. `three exchanges` in [engine.test.ts](../../../frontend/tests/unit/engine.test.ts) does the same with the WebAssembly build. The browser test `switch off the leader, and the market goes on` clicks through it as a computer and as a phone.

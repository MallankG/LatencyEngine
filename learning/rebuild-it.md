# Rebuild it yourself

Reading code feels like understanding it. It is not the same. This plan gets you to the point where you can write each part and defend each choice.

**The method:** make a branch, delete the body of one class, and write it again until the tests pass. Do not look at the old version until you are done. Then compare the two and write down what you missed.

| Step | Delete and rewrite | Done when | Rough effort |
|:---|:---|:---|:---|
| 1 | `Histogram` | `test_common` passes | One evening |
| 2 | `OrderPool` | `test_memory` passes | One evening |
| 3 | `IdMap` | `test_memory` passes | One weekend: `take` is hard |
| 4 | `SpscQueue` | `test_spsc` passes, also with ThreadSanitizer | Two evenings |
| 5 | `parse` for A, E, D, then the rest | `test_itch` passes | One or two evenings |
| 6 | `SideLadder`, first without cold | Ladder tests with nearby prices | One weekend |
| 7 | Cold levels and recentering | All ladder tests pass | One weekend |
| 8 | `match_and_rest` and `on_new` | `test_matching`, then the fuzz test | One weekend |
| 9 | `MoldReceiver`, first without the reorder buffer | `test_net` passes | One weekend |
| 10 | Icebergs, then `Uncross` | `test_matching`, then the fuzz test | One weekend |
| 11 | Raft elections: `raft/node.hpp` without the list | The vote tests in `test_raft` pass | One weekend |
| 12 | Raft's list: sending, comparing, agreeing | `test_raft` passes, with every planted bug noticed | Two weekends |
| 13 | `ClientSession`: numbers, and sending again | `test_cluster` and `test_cluster_sim` pass | One weekend |

## Then add something of your own

This is what makes it *your* project. Pick one, write a short decision record like the ones in `docs/architecture/decisions`, build it, test it, measure it:

- **Stop orders:** an order that sleeps until the price reaches a level, then becomes a normal one.
- **Two matching threads:** split the stocks between them and merge their market data.
- **Imbalance messages:** during an auction, publish the price and size it would have now.
- **Order limits by price:** refuse orders that are too far from the market. This also stops the "recenter ping-pong" from [SECURITY.md](../docs/SECURITY.md).
- **Shorten the shared journal:** save the books, drop the entries before them, and send the saved books to a copy that is far behind (section 7 of the Raft paper).
- **Replace a broken machine while trading goes on** (section 6 of the paper).
- **Kernel bypass on a real card:** run `--xdp` on hardware and compare zero copy with copy.

## Explain it out loud

Try each in two minutes, without notes:

1. What happens between a client sending an order and the trade appearing in the feed?
2. How do you find the best price, and why is it never in the cold part?
3. Why is there no lock between the two threads, and why is that safe?
4. A UDP packet is lost. What happens next, step by step?
5. What is the slowest part of the system, and what would you do about it?
6. Which design choice would you change now, and why?
7. The leader dies with your order on its way. What happens next, step by step, until you have your answer?
8. Why three machines and not two?

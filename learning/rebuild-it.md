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
| 9 | `MoldReceiver` | `test_net` passes | Two evenings |

## Then add something of your own

This is what makes it *your* project. Pick one, write a short decision record like the ones in `docs/architecture/decisions`, build it, test it, measure it:

- **Snapshot channel:** a trader that starts late gets the current book instead of all past messages.
- **Iceberg orders:** only part of the size is visible.
- **Reorder buffer:** keep early packets instead of go-back-N. Measure recovery time with 1% loss.
- **Opening auction:** collect orders, then find the one price that trades the most shares.
- **Kernel bypass:** receive packets with AF_XDP and compare with normal sockets. Needs a real machine.

## Explain it out loud

Try each in two minutes, without notes:

1. What happens between a client sending an order and the trade appearing in the feed?
2. How do you find the best price, and why is it never in the cold part?
3. Why is there no lock between the two threads, and why is that safe?
4. A UDP packet is lost. What happens next, step by step?
5. What is the slowest part of the system, and what would you do about it?
6. Which design choice would you change now, and why?

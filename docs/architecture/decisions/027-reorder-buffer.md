# 027: Keep early packets and ask only for what is missing

## Problem

With go-back-N ([013](013-market-data-transport.md)), one lost packet made the receiver throw away everything after it, and ask for all of it again. While the answer was on its way, still more packets arrived and were thrown away. At high message rates, one gap can cause the next request, and so on.

## Options

| Option | Good | Bad |
|---|---|---|
| Go-back-N | Almost no state | Asks again for messages that had already arrived |
| **Buffer of fixed size, ask only for the holes** (selective repeat) | Sends the least data. A gap closes as soon as the hole is filled | More code, and a size to choose |
| Buffer that grows | Any gap fits | Allocates memory at the worst moment. One forged number could use up all memory |

## Choice

`MoldReceiver` in [mold_udp.hpp](../../../engine/include/le/net/mold_udp.hpp) keeps up to 4,096 messages that came too early, one per 64-byte slot. The slot is the sequence number modulo 4,096, and it stores the full number. So nothing must be cleared: a slot counts only if it holds exactly the number we want.

```
arrived:   1 2 3 . . 6 7 . 9        ask for: 4-5 and 8
4-5 arrive: deliver 4 5 6 7         still waiting: 8
```

- Each hole gets its own request. If nothing moves for 5 ms, only the first hole is asked for again, because only that one blocks us.
- A message too far ahead for the buffer is dropped and asked for later. That is go-back-N again, but only for the part that does not fit.
- **A forged packet with a huge number** used to leave the receiver waiting forever. Now only the highest number seen during the last second counts. The real exchange repeats its number in every packet and at least ten times per second.

## Why

The buffer is touched only during a gap. Without a gap, the normal path has one more comparison.

## What it costs us

- 256 KB of memory per receiver.
- If the live feeds are silent for more than a second but old answers still arrive, the receiver can believe too early that it has everything. The next live packet corrects this.
- Somebody who sends forged packets all the time can still block us, and a forged message with a believable number is still accepted. Only signatures would help.

## When it would be the wrong choice

If loss is really rare and code size matters more, go-back-N is enough.

## How to check it

`Mold.AnyMixOfLossRepetitionAndReorderingGivesTheExactStream` loses, repeats and reorders packets of two feeds and also of the answers. `Mold.OnlyTheHolesAreRequested`, `Mold.AGapLargerThanTheBufferIsRepairedStepByStep` and `Mold.OneForgedHugeNumberIsForgottenAgain` check single rules. The demo with `DROP_A=10 DROP_B=10` prints the retransmitted messages and how long gaps lasted.

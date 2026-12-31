# 037: The market data goes on when the leader dies

## Problem

Traders build their books from a stream of numbered messages ([013](013-market-data-transport.md)). If the exchange dies and another one takes over, does everybody have to start again?

With the old exchange, yes. It takes the name of the feed session and the opening times from its own clock. Another machine would choose another name, and a receiver throws away messages of a session it does not know.

## Options

1. **A new session after each takeover.** Simple. But every receiver has to throw its books away and build new ones, at the worst possible moment.
2. **The leader sends its feed position to the others.** One more thing that can be half done when it dies.
3. **Every copy builds the feed itself**, from the same agreed orders, and only the leader sends it.

## Choice

Option 3. For that, nothing on the feed may come from a local clock:

- The first entry in the shared journal holds the first leader's time. The session name and the opening messages come from there.
- Each order carries the time at which the leader took it in. If a new leader's clock is a little behind, its orders get the last time that was used. Time on the feed never runs backwards.

A new leader knows exactly which message has which number. Orders that were agreed just before the crash are matched now, and it sends their messages (at most 256, it may be a repetition: the new leader cannot know what the old one still managed to send). Receivers drop what they already have. Whoever misses more sees it in the numbers and asks, as after any lost packet. **Every copy answers such requests**, not only the leader.

## Why

It costs almost nothing. The copies match the same orders anyway, so they produce the same messages anyway. And receivers needed no change: for them a takeover is a short silence and perhaps some repeated numbers. That is what they were built for.

## What it costs us

- Every copy does the work of building the feed, and keeps the last million messages in memory (64 MB).
- The feed is silent until there is a new leader. The market maker notices after one second and pulls its quotes. A takeover is normally faster than that.
- The last messages of an order can come a moment after a takeover, although the order was agreed before it. They are late, never wrong.
- The cluster never ends the session. Copies stop one by one, and none of them knows whether the day is over.

## When it would be the wrong choice

If building the feed were expensive compared with matching. Then the leader should build it, and send it to the others.

## How to check it

The simulation compares the feed of all copies in every run, and the planted bug `local-clock` must be noticed. In the kill test ([038](038-killing-real-programs.md)) a listener must get every message once, in the right order, under one session name, no matter who gets killed.

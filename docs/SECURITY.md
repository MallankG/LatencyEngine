# Security, on one page

This is a learning project for one machine or a small trusted network. **Do not connect it to the internet and do not use it with real money.** By default it listens only on `127.0.0.1` (this machine).

## What we protect

| Threat | Protection |
|---|---|
| Broken or random bytes from a client | The type and size are checked before a message is read. Anything else closes that connection |
| Broken UDP packets | All lengths are checked before any message is used. A bad packet has no effect |
| Broken ITCH messages | Exact length for each type, and a check of price, size and side. Tested with random bytes and a fuzzer |
| Bad values in a valid message | The engine checks them and rejects with a reason |
| A client acting on another client's order | The exchange sets the owner from the connection. The engine compares it on every cancel and replace |
| A client that does not read its replies | Its output buffer has a limit (1 MiB). Then it is disconnected |
| A client that sends faster than we match | Its bytes wait in its own TCP buffer. No memory grows without limit |
| A client that leaves | Its resting orders are cancelled, including orders still on their way to the book |
| Too many orders | A limit per client (16,384 open orders) and for the whole exchange |
| A flood of retransmit requests | At most 4 are answered per turn, with at most 2,048 messages each |

## What we do not protect

| Weakness | What could happen |
|---|---|
| No login | Anyone who can reach the TCP port can trade. One person with two connections counts as two owners |
| No encryption and no signatures | Anyone on the network can read everything and send fake packets |
| Fake market data | One forged packet with a huge sequence number puts a trader in a gap that never closes. One forged *first* packet makes it follow the wrong session and ignore the real one |
| Forged sender on a retransmit request | A 20-byte request can cause a much larger answer to be sent to somebody else |
| Only 16 connections, and no idle timeout | One program can take every place and keep it |
| No keep-alive on TCP | If a client's machine loses power or its cable, the exchange may not notice for a long time. Until then its orders stay in the book |
| No message rate limit on the exchange | One busy client can fill the shared command queue and slow down everybody. The trader's own rate limit protects only against its own bugs |
| **Slow books on purpose** | A client can place many orders at far-away prices, then add and cancel a much better one again and again. Each step moves the ladder's window ("recenter ping-pong"). Many deep price levels also make each far-away order slower |
| One command, much work | A large order that fills against thousands of small ones, or a fill-or-kill that checks thousands, holds up the matching thread for that long |
| Journal | Not encrypted, no checksum per command. When it is full, the exchange refuses everything, cancels included |

These are acceptable for a demo. For a real system, the first steps would be login, a rate limit per client, TCP keep-alive or protocol heartbeats, and a limit on how far an order may be from the market.

## If you find a problem

Open an issue with the input that triggers it. For a crash in a parser, please attach the exact bytes.

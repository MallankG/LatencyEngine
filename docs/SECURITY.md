# Security, on one page

This is a learning project for one machine or a small trusted network. **Do not connect it to the internet and do not use it with real money.** By default it listens only on `127.0.0.1` (this machine).

## What we protect

| Threat | Protection |
|---|---|
| Strangers | A login with account number and secret comes first. Secrets are compared in constant time, so that the time taken tells nothing. A wrong login closes the connection |
| Broken or random bytes from a client | The type and size are checked before a message is read. Anything else closes that connection |
| Broken UDP packets | All lengths are checked before any message is used. A bad packet has no effect |
| Broken ITCH messages | Exact length for each type, and a check of price, size and side. Tested with random bytes and a fuzzer |
| Bad values in a valid message | The engine checks them and rejects with a reason |
| A client acting on another client's order | The exchange sets the owner from the login. The engine compares it on every cancel and replace |
| A client that does not read its replies | Its output buffer has a limit (1 MiB). Then it is disconnected |
| A client that sends faster than we match | Its bytes wait in its own TCP buffer. No memory grows without limit |
| A client that floods | A message rate limit for each client. What is too much waits, nothing is dropped |
| A client that freezes | No heartbeat for about 5 seconds: it is disconnected |
| A client that leaves | Its resting orders are cancelled, including orders still on their way to the book, unless it asked at login to keep them |
| Auction commands | Only the operator account may send them |
| Too many orders | A limit per client (16,384 open orders) and for the whole exchange |
| A flood of retransmit requests | At most 4 are answered per turn, with at most 2,048 messages each |

## What we do not protect

| Weakness | What could happen |
|---|---|
| **No encryption and no signatures** | Anyone on the network can read everything, **including the login secrets**, and send fake packets |
| No accounts file | Without `--accounts`, every account number is accepted. The exchange prints a warning. Meant for tests only |
| The accounts file holds the secrets as plain text | Keep it readable only for the user that runs the exchange |
| Fake market data | A forged message with the right sequence number is believed. A constant stream of forged high numbers keeps a trader in a gap (a single one is forgotten after about a second). One forged *first* packet makes it follow the wrong session and ignore the real one |
| Forged sender on a retransmit request | A 20-byte request can cause a much larger answer to be sent to somebody else |
| Only 16 connections | One program can take every place for a while, even without a login: it is cut off only after about 5 seconds, and can come back |
| Snapshot service has no login | Anyone can read the books, and 16 slow clients can block it for 10 seconds at a time. Traders then use retransmission |
| **Slow books on purpose** | A client can place many orders at far-away prices, then add and cancel a much better one again and again. Each step moves the ladder's window ("recenter ping-pong"). Many deep price levels also make each far-away order slower |
| One command, much work | A large order that fills against thousands of small ones, or a fill-or-kill that checks thousands, holds up the matching thread for that long |
| **Cluster: messages between copies** | No password, no encryption. A copy only checks that the sender's address is that of a member. Whoever can fake an address in that network can make copies accept orders nobody sent, or stop the exchange. Keep these ports in a network of their own |
| `--xdp` | Needs root. A program that reads bytes from strangers should not have more rights than it needs |
| Journal | Not encrypted. The checksums find damage, not a clever change by an attacker. When it is nearly full, the exchange accepts only cancels |

These are acceptable for a demo. For a real system, the first steps would be encryption (TLS), hashed secrets, and a limit on how far an order may be from the market.

## The web page

It is only files: no server code, no login, no database, no cookies, no tracking. The browser keeps two settings: light or dark colours, and that the walkthrough was shown. The engine runs inside the visitor's browser, and a market data file that somebody opens is read there and sent nowhere.

- WebAssembly keeps the C++ in its own memory. A bug could stop the page, but not read the visitor's files.
- An opened file is untrusted: every length is checked before use, with tests on damaged files. Names from it are shown as text, limited to letters, digits and dots.
- The site's headers allow scripts and connections only from its own address, and other sites cannot put it in a frame.

## If you find a problem

Open an issue with the input that triggers it. For a crash in a parser, please attach the exact bytes.

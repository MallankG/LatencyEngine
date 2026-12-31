# 034: An order that is sent again must not trade twice

## Problem

The leader dies. A client has sent an order and got no reply. Three things may have happened: the order never arrived, it arrived and is lost, or it is agreed and only the reply is lost. The client cannot tell. If it sends the order again, it may trade twice. If it does not, the order may be missing.

## Options

| Option | Good | Bad |
|---|---|---|
| Leave it to the client | Nothing to build | Every client must compare its orders with the book after each takeover, and gets it wrong under stress |
| Refuse a `token` that was used before | No new field | The exchange must remember every token forever, and clients may use a token twice today |
| **Number the requests** | One number per account is enough to remember | The messages change |

## Choice

In cluster mode **both directions are counted**, for each account.

- The client numbers its requests 1, 2, 3... and keeps a copy of each until it knows that it is agreed.
- The exchange numbers its reports 1, 2, 3...
- After a reconnect, the client says "the last report I have is 57". The leader answers "I have your requests up to 31" and sends the reports from 58 on. The client sends its requests from 32 on again.

The number of the last request is part of the **shared state**: each copy changes it only when it applies an agreed entry. So a new leader knows it too. A copy takes a request only if its number is exactly one higher than the last. Everything else is skipped, on all copies in the same way. This holds even if two leaders put the same request into the list.

The leader answers a login only when its own first entry is agreed. Before that it cannot know which entries of the old leader count, and might say "I do not have your order" about one that is agreed a moment later.

The client's side is [cluster/client_session.hpp](../../../engine/include/le/cluster/client_session.hpp). It has no sockets in it, so the simulation tests the same code that real clients use.

The messages are described at the top of [net/order_entry.hpp](../../../engine/include/le/net/order_entry.hpp). The numbers use bytes that were reserved before, so no message has a new size. Without a cluster they are 0, and the login is the old one.

Two smaller rules:

- **Everybody is disconnected at a takeover, and that is not their fault.** Accounts that did not ask to keep their orders have 5 seconds to come back. Then their orders are cancelled, through the shared journal like everything else.
- **A program that starts fresh** knows no numbers. It gets the current ones and a list of its open orders, and goes on from there.

## Why

One number is enough because TCP keeps the order within a connection, and an account has only one connection at a time ([025](025-login-and-identity.md)). So "I have everything up to 31" says everything.

## What it costs us

- Every copy keeps the last 65,536 reports of each account, in memory. A client that misses more than that is told so (`TooFarBehind`) and must start fresh.
- Clients keep their unconfirmed requests. Heartbeats tell them which ones they may forget.
- "Exactly once" holds as long as the client program lives. If the client itself crashes, it has forgotten what it sent and must look at its open orders.

## When it would be the wrong choice

If one account sends over several connections at the same time. Then each connection needs numbers of its own.

## How to check it

The planted bug `no-request-numbers` ([033](033-simulated-cluster.md)) must be noticed. `Replica.ARepeatedRequestTradesOnce` and the `ClusterSession.*` tests show the single cases.

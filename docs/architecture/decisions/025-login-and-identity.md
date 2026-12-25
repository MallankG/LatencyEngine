# 025: Login, and orders that belong to an account

## Problem

Before, the owner of an order was the TCP connection. Anyone who could reach the port could trade. A client that lost its connection became somebody new, and its old orders were nobody's.

## Options

| Option | Good | Bad |
|---|---|---|
| No login | Simple | Anyone can trade. Identity ends with the connection |
| Client sends its owner number | Survives a reconnect | Anyone can claim any number |
| **Account number and shared secret** | Small, no library, one message | The secret crosses the network as clear text |
| Challenge and response (hash of a random number and the secret) | The secret is never sent | Needs a hash library. The orders themselves can still be read and changed |
| TLS | Solves login, reading and changing | A large library in the order path |

## Choice

The first message must be `Login`: account number, a secret of 16 to 32 bytes, and flags. Accounts come from a text file (`--accounts`), see [accounts.hpp](../../../engine/include/le/exchange/accounts.hpp).

- The **owner of an order is the account number**. It stays the same after a reconnect and after a restart.
- **One connection per account.** A second one is refused. Throwing out the first instead would let two copies of a program fight forever.
- An unknown account and a wrong secret get the same answer, and the comparison looks at every byte. So neither the answer nor its timing helps with guessing.
- After the login, the client gets a list of the orders it still has, then "end of status".
- By default a disconnect cancels all orders of the account. With `keep_orders` they stay.
- If commands of the previous connection are still under way, the login waits for them. So the list is always final.
- One account can be the **operator**. It can start and end auctions but cannot trade. The engine knows it as owner 0.
- Both sides send a heartbeat when they have nothing else to say. After 5 silent seconds the other side counts as dead.
- Each connection has a rate limit. A client that is too fast is not punished: we just read its next message later.

Without an accounts file, everybody gets in with any account number. That is only for tests and demos, and `le_exchange` prints a warning.

## Why

Reconnecting and restarting need an identity that lives longer than a connection. A shared secret is the smallest thing that gives one.

The IO thread now keeps its own copy of every open order ([open_orders.hpp](../../../engine/include/le/exchange/open_orders.hpp)). It finds an order by the slot number inside the order ID ([007](007-order-ids-carry-the-slot.md)), so it needs no hash table.

## What it costs us

- **The secret can be read by anyone who can record the network traffic.** It keeps honest programs apart. It does not stop an attacker on the same network.
- Secrets are stored as plain text in the file. Protect it with `chmod 600`.
- After a connection that died silently, the account is blocked for about 5 seconds, until the timeout.
- The copy of the open orders needs 32 bytes per possible order.
- The rate limit also delays cancels, because everything on one connection stays in order.

## When it would be the wrong choice

On any network you do not control. Then use TLS or a private line.

## How to check it

The `Login`, `Accounts`, `Heartbeat`, `RateLimit` and `Operator` tests in [test_sessions.cpp](../../../engine/tests/test_sessions.cpp). `Login.StatusEqualsTheBookAfterRandomTrading` compares the list with the engine's book.

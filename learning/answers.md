# Answers

Try first. Then check.

**1. Why computers are slow**
1. The array is contiguous: several items per cache line, and the CPU fetches ahead. The tree may miss the cache at every step.
2. Only 1.6 orders fit in a line instead of 2, and some orders cross two lines. More memory traffic, less fits in cache.
3. So the page faults happen before trading, not during it.
4. A good hash makes the next address look random. There is no pattern to spot.

**2. The C++ you need**
1. Two objects would hold the same pointer and both would unmap it. The second one unmaps memory that is gone, or that someone else now uses.
2. The compiler knows `memcpy`. With a small fixed size it becomes a single load.
3. So `index & (capacity - 1)` can replace a slow division, and so growing counters map to slots correctly even when they wrap around.
4. Faster builds, smaller programs, short error messages, and the ability to swap the implementation at run time.

**3. How a market works**
1. The older **buyer** gets 300 shares and the newer one gets 100, both at 100.01, the resting price. The newer one keeps 100.
2. It wants to earn the spread, not pay it. Post-only makes sure it never becomes the taker by accident.
3. Nearer the bid. There is more to sell than to buy.

**4. The order book**
1. I1: if there are orders, the window has some. I2: everything in cold is worse than the whole window. So the best is in the window.
2. It subtracts in signed 64-bit and converts to unsigned. A key below the window becomes a huge number, so `d >= span_` is true for "too low" and "too high".
3. When prices are spread very widely, when there are few orders, or when simple code matters more than speed.

**5. Memory without malloc**
1. The exchange picks the ids, so it can put the slot number inside. The trader has to accept whatever ids it is sent.
2. If it ran out after some trades, the order would be half done and could not be undone. Before matching, a reject changes nothing.
3. Entries that were pushed past that slot can no longer be found, because a search stops at the first empty slot.

**6. The matching engine**
1. The maker published that price first, and the taker agreed to that price or worse. The taker gets the better deal.
2. Reading the clock, random numbers, looping over a container ordered by pointer address, several threads racing, floating point that differs between builds.
3. Because reaching your own order stops the match. The total cannot tell you whether your own order is in the way.

**7. Threads without locks**
1. No other thread ever writes it, so it always sees its own latest value.
2. The reader only moves forward. The real free space is at least what we think it is. At worst we check again when we did not need to.
3. False sharing: the variables are on the same cache line.

**8. Bytes on the wire**
1. Prices go to many receivers, and new data is worth more than waiting for a resend. Orders are between two parties and must not be lost or reordered.
2. The next heartbeat carries a sequence number higher than the one you expect.
3. Every field is at a known position with a fixed size. JSON needs searching, text-to-number conversion and usually memory allocation.

**9. The whole system**
1. The matching thread may be waiting for the IO thread to empty the event queue. If both wait, neither ever moves.
2. It protects against the program crashing. It does not protect against power loss or a broken disk.
3. They could all trade before you can react. The limit must hold in the worst case.

**10. Measuring honestly**
1. It depends on what you need, but for a trading system usually not. The slow cases tend to come when it matters most.
2. Without it, the CPU may read the counter before earlier work finishes, or start the work before the first reading.
3. A test that waits for each reply sends nothing while the system is stuck, so it hides most of the delay.

**11. Proving it is correct**
1. A rule misunderstood the same way in both versions.
2. So a failure can be repeated, debugged, and shown to be fixed.
3. To the sanitizer the whole pool is one valid block. It does not know about our slots.

**12. Icebergs and auctions**
Exercise 1: at $5.01, 300 shares are wanted and 400 are offered, so 300 trade. At $5.02 it is also 300. At $5.00 and $4.99 only 100 are offered. The leftover is the same too, so the middle ($5.015) decides, rounded down to a cent: $5.01.
1. Its next part joins the back of the queue. Hiding has a price: you lose your place.
2. Trading continuously at a moment when many orders wait on both sides gives a wild first price. One auction price uses all of them at once.
3. Buyers who would have paid more, and sellers who would have taken less. Everybody trades at the same price.

**13. Coming back after a crash**
1. It is deterministic: no clock, no random numbers, one thread. The same commands always give the same state.
2. They were decided on a state that included the lost command. Without it, they may mean something else.
3. Otherwise messages sent between the snapshot and the start of listening are lost.

**14. Skipping the kernel**
1. Each call still switches into the kernel and copies the packet.
2. The kernel must not see the new index before the frame address is written, and must not reuse a frame while we still read it.
3. It joins the multicast group, and it catches packets that the filter leaves to the kernel, such as fragments.

**15. The same code in a browser**
1. It reads no clock, no random numbers and no pointers as values, and uses only integers. So the same commands give the same state on every machine.
2. The page would freeze while the C++ runs, and the market would stop while the page draws.
3. The standard says exactly which numbers `std::mt19937_64` gives, but leaves the method of the distributions to each library.
4. The old orders in the file were placed by people who never saw ours. Being filled at our own price depends on our place in the queue, and we cannot know it.

**16. Three machines that agree**
Exercise 1: with five, two may die. With four, only one, because more than half of four is three. So a fourth machine costs money and helps nothing. Exercise 3: with a long way, a second machine often stands for election before it has heard of the first one. The votes are split, and everybody has to wait again.
1. Each has more than half of the machines, so they would share at least one. That one has only one vote per term.
2. Before that, a new leader may go on without it. Then a trade that a client already knows about would have to be undone.
3. A machine that forgets its vote can vote again in the same term. Then there can be two leaders. A lost order can be replaced by the other copies, but nobody else remembers my vote.
4. A machine that has a newer last entry can still win an election and replace it. The entry is safe once an entry of the new leader's own term stands behind it on a majority.
5. It cannot tell "the others are dead" from "I cannot reach them". In the second case they may be trading without it.
6. If each machine used its own clock, the feed after a takeover would not fit the feed before it, and the copies would not hold the same history.

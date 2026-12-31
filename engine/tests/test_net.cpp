// Network framing without a network: MoldUDP64 packets, the order protocol, and
// a few checks of the socket helpers on loopback.
#include <gtest/gtest.h>

#include <chrono>
#include <random>
#include <thread>

#include "le/net/mold_udp.hpp"
#include "le/net/order_entry.hpp"

namespace {
using namespace le;
using namespace le::net;

using Packet = std::vector<std::uint8_t>;
constexpr MoldSession kSession{'T', 'E', 'S', 'T', '0', '0', '0', '0', '0', '1'};

// Message number n always has the same contents, so order is easy to check.
std::string text_of(std::uint64_t n) { return "message " + std::to_string(n); }

// Packets holding messages first..last, `per_packet` in each.
std::vector<Packet> make_packets(std::uint64_t first, std::uint64_t last, std::uint64_t per_packet) {
    std::vector<Packet> out;
    MoldPacketizer mold(kSession, first);
    const auto send = [&](const std::uint8_t* p, std::size_t n) { out.emplace_back(p, p + n); };
    for (std::uint64_t i = first; i <= last; ++i) {
        const std::string t = text_of(i);
        mold.add(reinterpret_cast<const std::uint8_t*>(t.data()), t.size(), send);
        if ((i - first + 1) % per_packet == 0) mold.flush(send);
    }
    mold.flush(send);
    return out;
}
Packet control_packet(std::uint64_t sequence, std::uint16_t count) {
    Packet p(kMoldHeader);
    write_mold_header(p.data(), {kSession, sequence, count});
    return p;
}

struct Receiver {
    MoldReceiver rx;
    std::vector<std::string> got;
    MoldStatus feed(const Packet& p) {
        // Copy into an exact-size heap block: AddressSanitizer then catches any
        // read past the end of the packet.
        const auto exact = std::make_unique<std::uint8_t[]>(p.size());
        std::copy(p.begin(), p.end(), exact.get());
        return rx.on_packet(exact.get(), p.size(), [&](const std::uint8_t* m, std::size_t n) {
            got.emplace_back(m, m + n);
        });
    }
    void expect_messages(std::uint64_t n) const {
        ASSERT_EQ(got.size(), n);
        for (std::uint64_t i = 0; i < n; ++i) ASSERT_EQ(got[i], text_of(i + 1));
    }
};

TEST(Mold, HeaderBytesFollowTheSpec) {
    const Packet p = make_packets(0x0102030405060708, 0x0102030405060708, 1).at(0);
    EXPECT_EQ(std::string(p.begin(), p.begin() + 10), "TEST000001");
    const Packet rest(p.begin() + 10, p.begin() + 22);
    EXPECT_EQ(rest, (Packet{1, 2, 3, 4, 5, 6, 7, 8, 0, 1, 0, static_cast<std::uint8_t>(p.size() - 22)}));
}

TEST(Mold, RoundTripAndPacketsStayUnderTheLimit) {
    Receiver r;
    const auto packets = make_packets(1, 1000, 1'000'000);  // only flushed when full
    EXPECT_GT(packets.size(), 5U);
    for (const auto& p : packets) {
        EXPECT_LE(p.size(), kMoldMaxPacket);
        EXPECT_EQ(r.feed(p), MoldStatus::Delivered);
    }
    r.expect_messages(1000);
    EXPECT_EQ(r.rx.expected(), 1001U);
}

TEST(Mold, LargestMessageFitsExactly) {
    std::vector<std::size_t> sizes;
    MoldPacketizer mold(kSession);
    const auto send = [&](const std::uint8_t*, std::size_t n) { sizes.push_back(n); };
    const Packet big(kMoldMaxMessage, 7);
    mold.add(big.data(), big.size(), send);
    mold.add(big.data(), 1, send);
    mold.flush(send);
    mold.flush(send);  // nothing left: sends nothing
    EXPECT_EQ(sizes, (std::vector<std::size_t>{kMoldMaxPacket, kMoldHeader + 3}));
}

TEST(Mold, SecondCopyIsADuplicate) {
    Receiver r;
    for (const auto& p : make_packets(1, 30, 3)) {
        EXPECT_EQ(r.feed(p), MoldStatus::Delivered);
        EXPECT_EQ(r.feed(p), MoldStatus::Duplicate);
    }
    r.expect_messages(30);
}

TEST(Mold, PartialOverlapDeliversOnlyTheNewPart) {
    Receiver r;
    r.feed(make_packets(1, 5, 5)[0]);
    EXPECT_EQ(r.feed(make_packets(3, 9, 7)[0]), MoldStatus::Delivered);
    r.expect_messages(9);
}

TEST(Mold, LaterMessagesWaitUntilTheMissingPartArrives) {
    Receiver r;
    const auto p = make_packets(1, 40, 10);
    EXPECT_EQ(r.feed(p[0]), MoldStatus::Delivered);
    EXPECT_EQ(r.feed(p[2]), MoldStatus::Gap);
    EXPECT_TRUE(r.rx.in_gap());
    r.expect_messages(10);
    EXPECT_EQ(r.feed(p[1]), MoldStatus::Delivered);
    EXPECT_FALSE(r.rx.in_gap());  // p[2] was waiting
    r.expect_messages(30);
    EXPECT_EQ(r.feed(p[2]), MoldStatus::Duplicate);
    EXPECT_EQ(r.feed(p[3]), MoldStatus::Delivered);
    r.expect_messages(40);
}

TEST(Mold, HeartbeatRevealsALostLastPacket) {
    Receiver r;
    r.feed(make_packets(1, 5, 5)[0]);
    EXPECT_EQ(r.feed(control_packet(6, 0)), MoldStatus::Heartbeat);
    EXPECT_FALSE(r.rx.in_gap());
    EXPECT_EQ(r.feed(control_packet(8, 0)), MoldStatus::Gap);
    EXPECT_TRUE(r.rx.in_gap());
    EXPECT_EQ(r.feed(control_packet(6, 0)), MoldStatus::Gap);  // old one, gap still open
}

TEST(Mold, EndOfSession) {
    Receiver r;
    r.feed(make_packets(1, 5, 5)[0]);
    EXPECT_EQ(r.feed(control_packet(9, kMoldEnd)), MoldStatus::Gap);  // not before we have it all
    r.feed(make_packets(6, 8, 3)[0]);
    EXPECT_EQ(r.feed(control_packet(9, kMoldEnd)), MoldStatus::EndOfSession);
    r.expect_messages(8);
}

TEST(Mold, OtherSessionIsIgnored) {
    Receiver r;
    r.feed(make_packets(1, 5, 5)[0]);
    Packet other = make_packets(6, 8, 3)[0];
    other[0] = 'X';
    EXPECT_EQ(r.feed(other), MoldStatus::WrongSession);
    EXPECT_FALSE(r.rx.in_gap());
    r.expect_messages(5);
}

TEST(Mold, MalformedPacketsHaveNoEffect) {
    const Packet good = make_packets(1, 5, 5)[0];
    Receiver r;
    for (std::size_t n = 0; n < good.size(); ++n)  // cut off at every possible place
        EXPECT_EQ(r.feed(Packet(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n))),
                  MoldStatus::Malformed)
            << n;
    Packet p = good;
    p.push_back(0);  // extra byte at the end
    EXPECT_EQ(r.feed(p), MoldStatus::Malformed);
    p = good;
    p[19] = 6;  // claims one message more than it has
    EXPECT_EQ(r.feed(p), MoldStatus::Malformed);
    p = good;
    p[20] = 0xFF;  // first message claims 65 KB
    EXPECT_EQ(r.feed(p), MoldStatus::Malformed);
    p = good;
    std::fill(p.begin() + 10, p.begin() + 18, std::uint8_t{0xFF});  // sequence wraps around
    EXPECT_EQ(r.feed(p), MoldStatus::Malformed);
    std::fill(p.begin() + 10, p.begin() + 18, std::uint8_t{0});  // numbers start at 1
    EXPECT_EQ(r.feed(p), MoldStatus::Malformed);
    EXPECT_TRUE(r.got.empty());
    EXPECT_FALSE(r.rx.in_gap());
    EXPECT_EQ(r.feed(good), MoldStatus::Delivered);
    r.expect_messages(5);
}

TEST(Mold, RandomBytesNeverCrash) {
    std::mt19937 rng(5);
    const Packet good = make_packets(1, 20, 20)[0];
    for (int i = 0; i < 50'000; ++i) {
        Receiver r;
        Packet p = good;
        for (unsigned k = 0; k <= rng() % 4; ++k) p[rng() % p.size()] = static_cast<std::uint8_t>(rng());
        p.resize(rng() % 3 ? p.size() : rng() % p.size());
        r.feed(p);
    }
}

TEST(Mold, RequestsAreRateLimitedAndCapped) {
    Receiver r;
    std::uint8_t out[kMoldHeader];
    EXPECT_FALSE(r.rx.make_request(out, 100, 50));  // nothing is missing
    r.feed(make_packets(1, 2, 2)[0]);
    r.feed(control_packet(10'003, 0));  // 3..10002 are missing
    ASSERT_TRUE(r.rx.make_request(out, 100, 50));
    MoldHeader h = read_mold_header(out);
    EXPECT_EQ(h.session, kSession);
    EXPECT_EQ(h.sequence, 3U);
    EXPECT_EQ(h.count, MoldReceiver::kMaxRequest);
    EXPECT_FALSE(r.rx.make_request(out, 149, 50));
    EXPECT_TRUE(r.rx.make_request(out, 150, 50));  // no answer: ask again
    // Once everything we asked for is in, ask for the next part at once.
    for (const auto& p : make_packets(3, 2 + MoldReceiver::kMaxRequest, 50)) r.feed(p);
    ASSERT_TRUE(r.rx.make_request(out, 151, 50));
    h = read_mold_header(out);
    EXPECT_EQ(h.sequence, 3 + MoldReceiver::kMaxRequest);
}

// Two lossy feeds plus an honest retransmit server must give the exact stream.
TEST(Mold, ArbitrationAndRecoveryUnderRandomLoss) {
    std::mt19937 rng(9);
    MoldHistory history(1 << 12);
    for (std::uint64_t i = 1; i <= 3000; ++i) {
        const std::string t = text_of(i);
        history.push(reinterpret_cast<const std::uint8_t*>(t.data()), t.size());
    }
    Receiver r;
    std::uint64_t only_one_copy = 0, now = 0;
    const auto recover = [&] {
        std::uint8_t req[kMoldHeader];
        while (r.rx.make_request(req, ++now, 1)) {
            const MoldHeader h = read_mold_header(req);
            MoldPacketizer mold(kSession, h.sequence);
            const auto send = [&](const std::uint8_t* p, std::size_t n) { r.feed(Packet(p, p + n)); };
            for (std::uint64_t s = h.sequence; s < h.sequence + h.count; ++s)
                mold.add(history[s].data, history[s].len, send);
            mold.flush(send);
        }
    };
    for (const auto& p : make_packets(1, 3000, 7)) {
        const bool a = rng() % 4 != 0, b = rng() % 4 != 0;
        only_one_copy += a != b;
        if (a) r.feed(p);
        if (b) r.feed(p);
        if (rng() % 10 == 0) recover();
    }
    r.feed(control_packet(3001, 0));
    recover();
    EXPECT_GT(only_one_copy, 50U);
    r.expect_messages(3000);
}

std::vector<MoldHeader> requests_of(Receiver& r, std::uint64_t now, std::uint64_t timeout = 1000) {
    std::vector<MoldHeader> v;
    std::uint8_t out[kMoldHeader];
    while (r.rx.make_request(out, now, timeout)) v.push_back(read_mold_header(out));
    return v;
}

TEST(Mold, OnlyTheHolesAreRequested) {
    Receiver r;
    const auto p = make_packets(1, 100, 10);
    for (const std::size_t i : {0U, 2U, 3U, 6U, 9U}) r.feed(p[i]);  // holes: 11-20, 41-60, 71-90
    auto q = requests_of(r, 100);
    ASSERT_EQ(q.size(), 3U);
    EXPECT_EQ(q[0].sequence, 11U);
    EXPECT_EQ(q[0].count, 10U);
    EXPECT_EQ(q[1].sequence, 41U);
    EXPECT_EQ(q[1].count, 20U);
    EXPECT_EQ(q[2].sequence, 71U);
    EXPECT_EQ(q[2].count, 20U);
    EXPECT_TRUE(requests_of(r, 1099).empty());
    r.feed(p[1]);  // the first hole closes, its answer to the second gets lost
    r.expect_messages(40);
    EXPECT_TRUE(requests_of(r, 1100).empty());  // progress: be patient again
    q = requests_of(r, 2100);
    ASSERT_EQ(q.size(), 1U);  // repeat what blocks us, not everything
    EXPECT_EQ(q[0].sequence, 41U);
    EXPECT_EQ(q[0].count, 20U);
    r.feed(p[5]);
    r.expect_messages(40);
    r.feed(p[4]);
    r.expect_messages(70);
    r.feed(p[7]);
    r.feed(p[8]);
    r.expect_messages(100);
    EXPECT_FALSE(r.rx.in_gap());
}

TEST(Mold, AGapLargerThanTheBufferIsRepairedStepByStep) {
    constexpr std::uint64_t kLast = 3 * MoldReceiver::kWindow;
    Receiver r;
    const auto p = make_packets(1, kLast, 8);
    r.feed(p[0]);
    for (std::size_t i = 2; i < p.size(); ++i) EXPECT_EQ(r.feed(p[i]), MoldStatus::Gap);
    r.expect_messages(8);
    r.feed(p[1]);  // one packet frees everything that found room in the buffer
    r.expect_messages(8 + MoldReceiver::kWindow);
    EXPECT_TRUE(r.rx.in_gap());
    std::uint64_t asked = 0;
    for (std::uint64_t now = 1; r.rx.in_gap(); now += 2000) {
        ASSERT_LT(now, 100'000U);
        for (const MoldHeader& h : requests_of(r, now)) {
            asked += h.count;
            for (const auto& again : make_packets(h.sequence, h.sequence + h.count - 1, 40)) r.feed(again);
        }
    }
    EXPECT_EQ(asked, kLast - 8 - MoldReceiver::kWindow);  // nothing was asked for twice
    r.expect_messages(kLast);
}

TEST(Mold, AMessageTooLongForTheBufferIsNotStoredButStillArrives) {
    const auto pack = [](std::uint64_t seq, std::size_t len) {
        Packet out;
        MoldPacketizer mold(kSession, seq);
        const auto send = [&](const std::uint8_t* p, std::size_t n) { out.assign(p, p + n); };
        const Packet big(len, static_cast<std::uint8_t>(seq));
        mold.add(big.data(), big.size(), send);
        mold.flush(send);
        return out;
    };
    Receiver r;
    r.feed(pack(2, kMoldMaxMessage));
    r.feed(pack(3, 54));
    r.feed(pack(4, 55));
    r.feed(pack(1, 1));
    EXPECT_EQ(r.got.size(), 1U);
    const auto q = requests_of(r, 1);
    ASSERT_EQ(q.size(), 2U);
    EXPECT_EQ(q[0].sequence, 2U);
    EXPECT_EQ(q[0].count, 1U);
    EXPECT_EQ(q[1].sequence, 4U);
    r.feed(pack(2, kMoldMaxMessage));
    r.feed(pack(4, 55));
    ASSERT_EQ(r.got.size(), 4U);
    EXPECT_EQ(r.got[1], std::string(kMoldMaxMessage, 2));
    EXPECT_EQ(r.got[2], std::string(54, 3));
    EXPECT_EQ(r.got[3], std::string(55, 4));
}

// Everything a network can do at once: two feeds, each losing, repeating and
// reordering packets, broken packets in between, and a retransmit server whose
// questions and answers get lost too. Out must come the exact stream.
TEST(Mold, AnyMixOfLossRepetitionAndReorderingGivesTheExactStream) {
    for (std::uint32_t seed = 1; seed <= 30; ++seed) {
        std::mt19937 rng(seed);
        constexpr std::uint64_t kLast = 6000;
        const std::size_t loss = rng() % 60;          // percent
        const std::size_t shuffle = 1 + rng() % 60; // how far a packet can be late
        std::vector<Packet> wire;
        for (int feed = 0; feed < 2; ++feed)
            for (const auto& p : make_packets(1, kLast, 1 + rng() % 12)) {
                if (rng() % 100 < loss) continue;
                wire.push_back(p);
                if (rng() % 10 == 0) wire.push_back(p);
            }
        // Merge the feeds, then swap packets that are close to each other.
        std::stable_sort(wire.begin(), wire.end(), [](const Packet& a, const Packet& b) {
            return read_mold_header(a.data()).sequence < read_mold_header(b.data()).sequence;
        });
        for (std::size_t i = 0; i + shuffle < wire.size(); ++i) std::swap(wire[i], wire[i + rng() % shuffle]);

        Receiver r;
        std::uint64_t now = 0;
        std::vector<Packet> answers;
        const auto serve = [&] {
            for (const MoldHeader& h : requests_of(r, ++now, 5)) {
                EXPECT_LE(h.sequence + h.count, kLast + 1);
                if (rng() % 4 == 0) continue;  // question lost
                for (const auto& p : make_packets(h.sequence, h.sequence + h.count - 1, 9))
                    if (rng() % 4) answers.push_back(p);
            }
            std::shuffle(answers.begin(), answers.end(), rng);
            while (!answers.empty() && rng() % 3) {
                r.feed(answers.back());
                answers.pop_back();
            }
        };
        for (const auto& p : wire) {
            if (rng() % 20 == 0) {  // broken packets must not disturb anything
                Packet bad = p;
                bad.resize(rng() % bad.size());
                EXPECT_EQ(r.feed(bad), MoldStatus::Malformed);
            }
            r.feed(p);
            if (rng() % 4 == 0) serve();
        }
        while (r.rx.expected() <= kLast && now < 100'000) {
            r.feed(control_packet(kLast + 1, 0));
            serve();
        }
        r.expect_messages(kLast);
        if (HasFatalFailure()) {
            ADD_FAILURE() << "seed " << seed;
            return;
        }
    }
}

TEST(Mold, OneForgedHugeNumberIsForgottenAgain) {
    Receiver r;
    const auto p = make_packets(1, 100, 10);
    r.feed(p[0]);
    r.feed(control_packet(1ULL << 60, 0));
    EXPECT_TRUE(r.rx.in_gap());
    std::uint64_t now = 1'000'000;
    requests_of(r, now, 10);  // asks for things nobody has
    r.feed(p[1]);             // the real stream goes on
    requests_of(r, now += 1999, 10);
    EXPECT_TRUE(r.rx.in_gap());
    requests_of(r, now += 1, 10);
    EXPECT_FALSE(r.rx.in_gap());
    r.feed(p[3]);  // and a real gap is still noticed and repaired
    EXPECT_TRUE(r.rx.in_gap());
    const auto q = requests_of(r, now += 10, 10);
    ASSERT_FALSE(q.empty());
    EXPECT_EQ(q[0].sequence, 21U);
    EXPECT_EQ(q[0].count, 10U);
    r.feed(p[2]);
    r.expect_messages(40);
    EXPECT_FALSE(r.rx.in_gap());
}

TEST(Mold, HoldKeepsEverythingUntilTheSnapshotSaysWhereToStart) {
    const auto p = make_packets(1, 200, 10);
    const auto check = [&](std::uint64_t next, std::uint64_t first_asked) {
        Receiver r;
        r.rx.hold();
        EXPECT_TRUE(r.rx.in_gap());
        for (std::size_t i = 10; i < 15; ++i) EXPECT_EQ(r.feed(p[i]), MoldStatus::Gap);  // from 101 on
        EXPECT_TRUE(r.got.empty());
        EXPECT_TRUE(requests_of(r, 1).empty());
        r.rx.join(next, [&](const std::uint8_t* m, std::size_t n) { r.got.emplace_back(m, m + n); });
        if (first_asked != 0) {
            const auto q = requests_of(r, 1);
            ASSERT_EQ(q.size(), 1U);
            EXPECT_EQ(q[0].sequence, first_asked);
            EXPECT_EQ(q[0].sequence + q[0].count, 101U);
            for (const auto& again : make_packets(first_asked, 100, 10)) r.feed(again);
        }
        for (std::size_t i = 15; i < 20; ++i) EXPECT_EQ(r.feed(p[i]), MoldStatus::Delivered);
        ASSERT_EQ(r.got.size(), 201 - next);
        for (std::uint64_t n = next; n <= 200; ++n) ASSERT_EQ(r.got[n - next], text_of(n));
        EXPECT_FALSE(r.rx.in_gap());
    };
    check(123, 0);   // in the middle of what is waiting
    check(101, 0);   // exactly at its start
    check(151, 0);   // exactly behind it
    check(90, 90);   // the snapshot is a little older
    check(1, 1);     // no snapshot: everything from the start
}

TEST(Mold, HistoryKeepsTheNewestMessages) {
    MoldHistory h(8);
    EXPECT_EQ(h.oldest(), 1U);
    for (std::uint8_t i = 1; i <= 20; ++i) {
        h.push(&i, 1);
        EXPECT_EQ(h.next(), i + 1U);
        EXPECT_EQ(h.oldest(), i <= 8 ? 1U : i - 7U);
        for (std::uint64_t s = h.oldest(); s < h.next(); ++s) ASSERT_EQ(h[s].data[0], s);
    }
    EXPECT_THROW(MoldHistory(6), std::invalid_argument);
}

// ---------------- order protocol ----------------

TEST(OrderEntry, EveryFieldSurvivesAndOneByteAtATimeWorks) {
    NewMsg n;
    n.display = 100;
    n.token = 0x1122334455667788;
    n.symbol = 513;
    n.side = Side::Sell;
    n.ord = OrdType::Fok;
    n.qty = 700;
    n.price = 1'234'500;
    CancelMsg x;
    x.token = 5;
    x.order_id = 0xAABBCCDDEE;
    ReplaceMsg r;
    r.token = 6;
    r.order_id = 77;
    r.qty = 300;
    r.price = 99'900;
    std::vector<std::uint8_t> wire(sizeof n + sizeof x + sizeof r);
    std::memcpy(wire.data(), &n, sizeof n);
    std::memcpy(wire.data() + sizeof n, &x, sizeof x);
    std::memcpy(wire.data() + sizeof n + sizeof x, &r, sizeof r);

    ByteBuffer in(40);  // tiny, so that it has to compact on the way
    std::vector<Command> got;
    for (const std::uint8_t byte : wire) {
        ASSERT_TRUE(in.append(&byte, 1));
        while (next_frame(in) == Frame::Ready) {
            Command c;
            ASSERT_TRUE(take_command(in, c));
            got.push_back(c);
        }
        ASSERT_EQ(next_frame(in), Frame::NeedMore);
    }
    ASSERT_EQ(got.size(), 3U);
    EXPECT_EQ(got[0].type, CmdType::New);
    EXPECT_EQ(got[0].token, n.token);
    EXPECT_EQ(got[0].symbol, 513);
    EXPECT_EQ(got[0].side, Side::Sell);
    EXPECT_EQ(got[0].ord, OrdType::Fok);
    EXPECT_EQ(got[0].qty, 700U);
    EXPECT_EQ(got[0].price, 1'234'500);
    EXPECT_EQ(got[0].display, 100U);
    EXPECT_EQ(got[0].owner, 0U);  // only the gateway may fill this in
    EXPECT_EQ(got[1].type, CmdType::Cancel);
    EXPECT_EQ(got[1].token, 5U);
    EXPECT_EQ(got[1].order_id, 0xAABBCCDDEEU);
    EXPECT_EQ(got[2].type, CmdType::Replace);
    EXPECT_EQ(got[2].order_id, 77U);
    EXPECT_EQ(got[2].qty, 300U);
    EXPECT_EQ(got[2].price, 99'900);
}

TEST(OrderEntry, OnlyTheExactTypeAndLengthIsAccepted) {
    for (unsigned type = 0; type < 256; ++type)
        for (unsigned len = 0; len < 256; ++len) {
            ByteBuffer in(256);
            const std::uint8_t head[2] = {static_cast<std::uint8_t>(type), static_cast<std::uint8_t>(len)};
            in.append(head, 2);
            const bool good = (type == 'L' && len == 40) || (type == 'N' && len == 32) ||
                              (type == 'X' && len == 24) || (type == 'R' && len == 32) ||
                              (type == 'B' && len == 24) || (type == 'U' && len == 24) ||
                              (type == 'A' && len == 16) || (type == 'J' && len == 16) ||
                              (type == 'H' && len == 8) || (type == 'E' && len == 48) ||
                              (type == 'C' && len == 48) || (type == 'c' && len == 24);
            ASSERT_EQ(next_frame(in), good ? Frame::NeedMore : Frame::Garbage) << type << " " << len;
        }
}

TEST(OrderEntry, ExecReportFromAClientIsRefused) {
    ByteBuffer in(64);
    const ExecReport r;
    in.append(&r, sizeof r);
    ASSERT_EQ(next_frame(in), Frame::Ready);
    Command c;
    EXPECT_FALSE(take_command(in, c));
}

TEST(OrderEntry, ReasonNames) {
    EXPECT_STREQ(reason_name(Reason::None), "None");
    EXPECT_STREQ(reason_name(Reason::IocRemainder), "IocRemainder");
    EXPECT_STREQ(reason_name(kTooManyOrders), "TooManyOrders");
    EXPECT_STREQ(reason_name(Reason{77}), "?");
}

TEST(ByteBuffer, RefusesWhatDoesNotFitAndReusesSpace) {
    ByteBuffer b(8);
    EXPECT_TRUE(b.append("abcdef", 6));
    EXPECT_FALSE(b.append("xyz", 3));
    EXPECT_EQ(b.size(), 6U);  // a refused append changes nothing
    b.consume(4);
    EXPECT_TRUE(b.append("ghijkl", 6));
    EXPECT_EQ(std::string(b.data(), b.data() + b.size()), "efghijkl");
    EXPECT_EQ(b.room(), 0U);
}

// ---------------- sockets ----------------

TEST(Socket, ParseEndpoint) {
    const Endpoint e = parse_endpoint("239.1.2.3:5001");
    EXPECT_EQ(e.ip, "239.1.2.3");
    EXPECT_EQ(e.port, 5001);
    EXPECT_TRUE(is_multicast(to_sockaddr(e)));
    EXPECT_FALSE(is_multicast(to_sockaddr({"127.0.0.1", 1})));
    for (const char* bad : {"", "1.2.3.4", "1.2.3.4:", "1.2.3.4:x", "1.2.3.4:70000", "1.2.3.4:5 "})
        EXPECT_THROW(parse_endpoint(bad), std::invalid_argument) << bad;
    EXPECT_THROW(to_sockaddr({"localhost", 1}), std::invalid_argument);
}

TEST(Socket, SetupErrorsThrow) {
    const Fd listener = tcp_listen({"127.0.0.1", 0});
    const std::uint16_t port = local_port(listener);
    ASSERT_NE(port, 0);
    const Fd udp = udp_receiver({"127.0.0.1", 0});
    EXPECT_THROW(udp_receiver({"127.0.0.1", local_port(udp)}), std::system_error);  // port in use
    std::uint16_t closed = 0;
    { closed = local_port(tcp_listen({"127.0.0.1", 0})); }
    EXPECT_THROW(tcp_connect({"127.0.0.1", closed}), std::system_error);
}

TEST(Socket, DeadPeerDetectionIsSwitchedOn) {
    const Fd fd = make_socket(SOCK_STREAM);
    detect_dead_peer(fd);
    const auto option = [&](int level, int name) {
        int v = -1;
        socklen_t len = sizeof v;
        getsockopt(fd.get(), level, name, &v, &len);
        return v;
    };
    EXPECT_EQ(option(SOL_SOCKET, SO_KEEPALIVE), 1);
    EXPECT_EQ(option(IPPROTO_TCP, TCP_KEEPIDLE), 5);
    EXPECT_EQ(option(IPPROTO_TCP, TCP_KEEPINTVL), 1);
    EXPECT_EQ(option(IPPROTO_TCP, TCP_KEEPCNT), 3);
    EXPECT_EQ(option(IPPROTO_TCP, TCP_USER_TIMEOUT), 8000);
}

TEST(Socket, UdpSurvivesNobodyListening) {
    std::uint16_t port = 0;
    { port = local_port(udp_receiver({"127.0.0.1", 0})); }
    const Fd tx = udp_sender({"127.0.0.1", port});
    const std::uint8_t byte = 42;
    for (int i = 0; i < 3; ++i) udp_send(tx, &byte, 1);  // each earns a "refused" from the kernel
    const Fd rx = udp_receiver({"127.0.0.1", port});
    udp_send(tx, &byte, 1);  // must arrive although an old error was pending
    std::uint8_t buf[8] = {};
    std::size_t n = 0;
    for (int i = 0; i < 2000 && n == 0; ++i) {
        n = udp_recv(rx, buf, sizeof buf);
        if (n == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(n, 1U);
    EXPECT_EQ(buf[0], 42);
}
}  // namespace

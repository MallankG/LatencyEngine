// AF_XDP receiver. The parser tests run anywhere. The others need root: they
// build a private network, and skip with a reason where that is not allowed.
#include <gtest/gtest.h>
#include <linux/if_packet.h>

#include <functional>
#include <random>
#include <thread>

#include "le/exchange/exchange.hpp"
#include "le/net/xdp_receiver.hpp"
#include "le/net/xdp_veth_lab.hpp"
#include "le/trading/trader.hpp"

namespace {
using namespace le;
using namespace le::net;
using itch::store_be;
using Bytes = std::vector<std::uint8_t>;

const Endpoint kFeedA{"239.192.0.1", 31001}, kFeedB{"239.192.0.2", 31002};

struct Shape {  // what to build; the defaults are a normal packet of feed A
    std::string payload = "hello feed";
    Endpoint to = kFeedA;
    bool vlan = false;
    std::size_t options = 0;  // extra IPv4 header bytes
    std::uint16_t fragment = 0;
    std::uint8_t protocol = IPPROTO_UDP;
    std::size_t padding = 0;
};
std::size_t ip_start(const Shape& s) { return kEthHeader + (s.vlan ? kVlanTag : 0); }

void fix_checksum(std::uint8_t* ip) {
    const std::size_t len = (ip[0] & 15U) * 4U;
    store_be<std::uint16_t>(ip + 10, 0);
    store_be<std::uint16_t>(ip + 10, static_cast<std::uint16_t>(~ipv4_header_sum(ip, len)));
}
Bytes build(const Shape& s) {
    const std::size_t eth = ip_start(s), header = kIpv4Header + s.options;
    const std::size_t udp_len = kUdpHeader + s.payload.size();
    Bytes f(eth + header + udp_len + s.padding, 0);
    std::memcpy(f.data(), "\x01\x00\x5e\x40\x00\x01\x02\x00\x00\x00\x00\x01", 12);
    if (s.vlan) {
        store_be<std::uint16_t>(&f[12], 0x8100);
        store_be<std::uint16_t>(&f[14], 100);
    }
    store_be<std::uint16_t>(&f[eth - 2], 0x0800);
    std::uint8_t* ip = &f[eth];
    ip[0] = static_cast<std::uint8_t>(0x40 | (header / 4));
    store_be<std::uint16_t>(ip + 2, static_cast<std::uint16_t>(header + udp_len));
    store_be<std::uint16_t>(ip + 6, s.fragment);
    ip[8] = 1;
    ip[9] = s.protocol;
    std::memcpy(ip + 12, "\x0a\x4d\x00\x01", 4);
    const sockaddr_in to = to_sockaddr(s.to);
    std::memcpy(ip + 16, &to.sin_addr, 4);
    for (std::size_t i = 0; i < s.options; ++i) ip[kIpv4Header + i] = 1;  // "no operation"
    fix_checksum(ip);
    std::uint8_t* udp = ip + header;
    store_be<std::uint16_t>(udp, 9);
    store_be<std::uint16_t>(udp + 2, s.to.port);
    store_be<std::uint16_t>(udp + 4, static_cast<std::uint16_t>(udp_len));
    std::memcpy(udp + kUdpHeader, s.payload.data(), s.payload.size());
    return f;
}
FrameStatus parse(const Bytes& f, UdpFrame& out) {
    return parse_udp_frame(f.data(), f.size(), out);
}
FrameStatus status_of(const Bytes& f) {
    UdpFrame out;
    return parse(f, out);
}
std::string text(const std::uint8_t* p, std::size_t n) {
    return {reinterpret_cast<const char*>(p), n};
}
void expect_payload(const Shape& s) {
    const Bytes f = build(s);
    UdpFrame out;
    ASSERT_EQ(parse(f, out), FrameStatus::Ok);
    EXPECT_EQ(text(out.payload, out.len), s.payload);
    EXPECT_EQ(out.dst_ip, ntohl(to_sockaddr(s.to).sin_addr.s_addr));
    EXPECT_EQ(out.dst_port, s.to.port);
}

// ---------------- the parser ----------------

TEST(XdpFrame, FindsThePayload) {
    expect_payload({});
    expect_payload({.payload = ""});
    expect_payload({.to = kFeedB, .vlan = true});
    expect_payload({.options = 4});
    expect_payload({.vlan = true, .options = 40});
    expect_payload({.payload = "x", .padding = 17});  // padding is not payload
    expect_payload({.payload = std::string(1472, 'm')});
}

TEST(XdpFrame, DontFragmentBitIsNotAFragment) { expect_payload({.fragment = 0x4000}); }

TEST(XdpFrame, RefusesOtherTraffic) {
    EXPECT_EQ(status_of(build({.protocol = IPPROTO_TCP})), FrameStatus::NotUdp);
    EXPECT_EQ(status_of(build({.fragment = 0x2000})), FrameStatus::Fragment);  // first piece
    EXPECT_EQ(status_of(build({.fragment = 185})), FrameStatus::Fragment);     // last piece
    Bytes f = build({});
    store_be<std::uint16_t>(&f[12], 0x0806);  // ARP
    EXPECT_EQ(status_of(f), FrameStatus::NotIpv4);
    f = build({});
    f[14] = 0x65;  // says version 6
    EXPECT_EQ(status_of(f), FrameStatus::NotIpv4);
    f = build({.vlan = true});
    store_be<std::uint16_t>(&f[16], 0x8100);  // a second tag
    EXPECT_EQ(status_of(f), FrameStatus::NotIpv4);
}

TEST(XdpFrame, RefusesLengthsThatLie) {
    Bytes f = build({});
    f[14] = 0x44;  // 16-byte header
    EXPECT_EQ(status_of(f), FrameStatus::BadIpHeader);
    f = build({});
    f[14 + 8] ^= 1;  // one flipped bit
    EXPECT_EQ(status_of(f), FrameStatus::BadIpHeader);

    const auto with_ip_total = [](std::uint16_t total) {
        Bytes b = build({});
        store_be<std::uint16_t>(&b[14 + 2], total);
        fix_checksum(&b[14]);
        return status_of(b);
    };
    EXPECT_EQ(with_ip_total(19), FrameStatus::BadIpHeader);
    EXPECT_EQ(with_ip_total(27), FrameStatus::BadUdpLength);  // no room for a UDP header
    EXPECT_EQ(with_ip_total(37), FrameStatus::BadUdpLength);  // UDP needs 38
    EXPECT_EQ(with_ip_total(38), FrameStatus::Ok);
    EXPECT_EQ(with_ip_total(39), FrameStatus::TooShort);

    const auto with_udp_length = [](std::uint16_t len) {
        Bytes b = build({});
        store_be<std::uint16_t>(&b[14 + 20 + 4], len);
        return status_of(b);
    };
    EXPECT_EQ(with_udp_length(0), FrameStatus::BadUdpLength);
    EXPECT_EQ(with_udp_length(7), FrameStatus::BadUdpLength);
    EXPECT_EQ(with_udp_length(8), FrameStatus::Ok);
    EXPECT_EQ(with_udp_length(19), FrameStatus::BadUdpLength);
}

// Copies into a block of exactly that size, so that AddressSanitizer sees any
// read past the end.
TEST(XdpFrame, EveryTruncationIsRefused) {
    for (const Shape& s : {Shape{}, Shape{.vlan = true}, Shape{.options = 40}}) {
        const Bytes whole = build(s);
        for (std::size_t n = 0; n < whole.size(); ++n) {
            const auto cut = std::make_unique<std::uint8_t[]>(n);
            std::memcpy(cut.get(), whole.data(), n);
            UdpFrame out;
            EXPECT_NE(parse_udp_frame(cut.get(), n, out), FrameStatus::Ok) << n;
        }
    }
}

// Random damage to a valid packet, some of it with a repaired checksum so that
// the checks behind the checksum are reached too.
Bytes damaged(std::mt19937& rng) {
    const auto below = [&](std::size_t n) { return static_cast<std::size_t>(rng() % n); };
    Shape s;
    s.vlan = below(2) != 0;
    s.options = below(11) * 4;
    s.payload.resize(below(30), 'x');
    if (below(2) != 0) s.to = kFeedB;
    Bytes f = build(s);
    for (std::size_t i = below(4); i > 0; --i)
        f[below(f.size())] = static_cast<std::uint8_t>(rng());
    const std::size_t ip = ip_start(s);
    if (below(2) != 0 && ip + (f[ip] & 15U) * 4U <= f.size()) fix_checksum(&f[ip]);
    if (below(4) == 0) f.resize(below(f.size() + 1));
    return f;
}

TEST(XdpFrame, RandomDamageNeverReadsOutside) {
    std::mt19937 rng(29);
    int ok = 0;
    for (int i = 0; i < 200'000; ++i) {
        const Bytes f = damaged(rng);
        const auto exact = std::make_unique<std::uint8_t[]>(f.size());
        if (!f.empty()) std::memcpy(exact.get(), f.data(), f.size());
        UdpFrame out;
        if (parse_udp_frame(exact.get(), f.size(), out) != FrameStatus::Ok) continue;
        ++ok;
        ASSERT_GE(out.payload, exact.get());
        ASSERT_LE(out.payload + out.len, exact.get() + f.size());
    }
    EXPECT_GT(ok, 10'000);
}

// ---------------- the real thing, on a private network ----------------

// Each test runs in its own thread, because entering a namespace changes the
// thread for good. When the thread ends, the namespaces and cards disappear.
class Xdp : public ::testing::Test {
protected:
    void in_lab(const std::function<void(const VethLab&)>& body) {
        std::string skip;
        std::thread([&] {
            std::unique_ptr<VethLab> lab;
            try {  // Only the ingredients may be missing. Our own code may not fail.
                lab = std::make_unique<VethLab>();
                (void)make_xsk_map(1);
                if (!Fd(::socket(AF_XDP, SOCK_RAW | SOCK_CLOEXEC, 0))) throw_errno("AF_XDP socket");
            } catch (const std::system_error& e) {
                skip = e.what();
                return;
            }
            try {
                body(*lab);
            } catch (const std::exception& e) {
                ADD_FAILURE() << e.what();
            }
        }).join();
        if (!skip.empty()) GTEST_SKIP() << "AF_XDP not available here: " << skip;
    }
    static void in_sender(const VethLab& lab, const std::function<void()>& body) {
        std::thread([&] {
            try {
                lab.enter_sender();
                body();
            } catch (const std::exception& e) {
                ADD_FAILURE() << e.what();
            }
        }).join();
    }
    static void send_text(const Endpoint& to, const std::string& s) {
        const Fd fd = udp_sender(to, VethLab::kTxIp);
        ASSERT_EQ(::send(fd.get(), s.data(), s.size(), 0), static_cast<ssize_t>(s.size()));
    }
    // Polls until `n` packets arrived or 3 seconds passed.
    static std::vector<std::string> take(XdpReceiver& rx, std::size_t n) {
        std::vector<std::string> got;
        const std::uint64_t end = mono_ns() + 3'000'000'000;
        while (got.size() < n && mono_ns() < end)
            rx.poll([&](const std::uint8_t* p, std::size_t len) { got.push_back(text(p, len)); });
        return got;
    }
};

TEST_F(Xdp, DeliversBothFeedsInEveryMode) {
    in_lab([](const VethLab& lab) {
        for (const XdpMode first : {XdpMode::NativeZeroCopy, XdpMode::GenericCopy}) {
            XdpReceiver rx({.interface = VethLab::kRx, .first_try = first}, {kFeedA, kFeedB});
            EXPECT_GE(rx.mode(), first);
            in_sender(lab, [] {
                send_text(kFeedA, "a1");
                send_text(kFeedB, std::string(1472, 'b'));  // a full Ethernet packet
                send_text(kFeedA, "a2");
            });
            EXPECT_EQ(take(rx, 3), (std::vector<std::string>{"a1", std::string(1472, 'b'), "a2"}));
            const XdpStats s = rx.stats();
            EXPECT_EQ(s.packets, 3U) << to_string(rx.mode());  // really through the ring
            EXPECT_EQ(s.fallback + s.malformed + s.dropped, 0U);
        }
    });
}

// The real thing: exchange on one side of the cable, trader with AF_XDP on the other.
TEST_F(Xdp, TraderQuotesFromAnXdpFeed) {
    in_lab([](const VethLab& lab) {
        TraderConfig tc;
        tc.feed_a = kFeedA;
        tc.feed_b = kFeedB;
        tc.xdp_interface = VethLab::kRx;
        tc.max_orders = 10'000;
        tc.stale_ns = 60'000'000'000;
        Trader trader(tc);

        std::unique_ptr<Exchange> ex;  // a socket stays in the namespace where it was made
        in_sender(lab, [&] {
            ExchangeConfig cfg;
            cfg.tcp = cfg.retransmit = {VethLab::kTxIp, 0};
            cfg.interface_ip = VethLab::kTxIp;
            cfg.feed_a = kFeedA;
            cfg.feed_b = kFeedB;
            cfg.symbols = {"AAPL"};
            cfg.max_orders = 10'000;
            cfg.history_messages = 1 << 14;
            ex = std::make_unique<Exchange>(cfg);
        });
        ASSERT_NE(ex, nullptr);
        const Endpoint orders{VethLab::kTxIp, ex->tcp_port()};
        trader.connect(orders, {VethLab::kTxIp, ex->retransmit_port()});
        OrderClient other(orders, Credentials{.account = 7});
        other.send_new(1, 0, Side::Buy, OrdType::Limit, 100, 1'499'000);
        other.send_new(2, 0, Side::Sell, OrdType::Limit, 100, 1'501'000);

        // Two orders of the other client plus a quote on each side.
        const std::uint64_t end = mono_ns() + 5'000'000'000;
        while (ex->engine().pool().live() != 4 && mono_ns() < end) {
            ex->io_poll();
            while (ex->match_poll()) {}
            ex->io_poll();
            trader.poll();
            other.poll([](const ExecReport&) {});
        }
        EXPECT_EQ(ex->engine().pool().live(), 4U);
        EXPECT_GT(trader.xdp()->stats().packets, 0U);
        EXPECT_EQ(trader.stats().bad_messages + trader.stats().bad_packets, 0U);
    });
}

// More packets than frames, so every frame and ring slot is used many times.
TEST_F(Xdp, FramesAreRecycled) {
    in_lab([](const VethLab& lab) {
        XdpReceiver rx({.interface = VethLab::kRx, .frames = 64}, {kFeedA});
        std::uint32_t expected = 0;
        for (int round = 0; round < 200; ++round) {
            in_sender(lab, [&] {
                const Fd fd = udp_sender(kFeedA, VethLab::kTxIp);
                for (std::uint32_t i = 0; i < 48; ++i) {
                    const std::string s = std::to_string(expected + i);
                    ASSERT_GT(::send(fd.get(), s.data(), s.size(), 0), 0);
                }
            });
            for (const std::string& s : take(rx, 48)) ASSERT_EQ(s, std::to_string(expected++));
            ASSERT_EQ(expected, 48U * static_cast<unsigned>(round + 1));
        }
        EXPECT_EQ(rx.stats().dropped, 0U);
    });
}

TEST_F(Xdp, OverflowIsCountedAndSurvived) {
    in_lab([](const VethLab& lab) {
        XdpReceiver rx({.interface = VethLab::kRx, .frames = 64}, {kFeedA});
        in_sender(lab, [] {
            const Fd fd = udp_sender(kFeedA, VethLab::kTxIp);
            for (int i = 0; i < 200; ++i) ASSERT_GT(::send(fd.get(), "old", 3, 0), 0);
        });
        EXPECT_EQ(take(rx, 64).size(), 64U);
        EXPECT_EQ(rx.stats().dropped, 136U);
        in_sender(lab, [] { send_text(kFeedA, "new"); });
        EXPECT_EQ(take(rx, 1), std::vector<std::string>{"new"});
    });
}

TEST_F(Xdp, OtherTrafficStillReachesTheKernel) {
    in_lab([](const VethLab& lab) {
        const Fd other = udp_receiver({VethLab::kRxIp, 4000});
        const Fd listener = tcp_listen({VethLab::kRxIp, 4001});
        XdpReceiver rx({.interface = VethLab::kRx}, {kFeedA});
        in_sender(lab, [] {
            send_text({VethLab::kRxIp, 4000}, "for the kernel");
            (void)tcp_connect({VethLab::kRxIp, 4001});  // throws if the handshake fails
        });
        std::uint8_t buf[64];
        std::size_t n = 0;
        for (const auto end = mono_ns() + 3'000'000'000; n == 0 && mono_ns() < end;)
            n = udp_recv(other, buf, sizeof buf);
        EXPECT_EQ(text(buf, n), "for the kernel");
        EXPECT_EQ(rx.stats().packets, 0U);
    });
}

// Too big for one packet: the kernel splits it, the filter leaves the pieces
// alone, the kernel joins them, and we read the result from the normal socket.
TEST_F(Xdp, FragmentsArriveThroughTheNormalSocket) {
    in_lab([](const VethLab& lab) {
        XdpReceiver rx({.interface = VethLab::kRx}, {kFeedA});
        const std::string big(5000, 'z');
        in_sender(lab, [&] { send_text(kFeedA, big); });
        EXPECT_EQ(take(rx, 1), std::vector<std::string>{big});
        EXPECT_EQ(rx.stats().fallback, 1U);
        EXPECT_EQ(rx.stats().packets, 0U);
    });
}

// Hand-built frames put on the cable as they are: a VLAN tag, and a packet that
// the filter accepts but the stricter parser must refuse.
TEST_F(Xdp, RawFramesOnTheWire) {
    in_lab([](const VethLab& lab) {
        XdpReceiver rx({.interface = VethLab::kRx}, {kFeedA});
        in_sender(lab, [] {
            const Fd fd(::socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(0x0800)));
            ASSERT_TRUE(fd);
            sockaddr_ll to{};
            to.sll_family = AF_PACKET;
            to.sll_ifindex = static_cast<int>(if_nametoindex(VethLab::kTx));
            Bytes broken = build({});
            broken[14 + 10] ^= 0xFF;  // IP checksum
            for (const Bytes& f : {broken, build({.payload = "tagged", .vlan = true}),
                                   build({.payload = "options", .options = 8})})
                ASSERT_GT(::sendto(fd.get(), f.data(), f.size(), 0,
                                   reinterpret_cast<const sockaddr*>(&to), sizeof to),
                          0);
        });
        EXPECT_EQ(take(rx, 2), (std::vector<std::string>{"tagged", "options"}));
        EXPECT_EQ(rx.stats().malformed, 1U);
    });
}

TEST_F(Xdp, ClosingGivesTheCardBack) {
    in_lab([](const VethLab& lab) {
        for (int i = 0; i < 3; ++i) XdpReceiver({.interface = VethLab::kRx}, {kFeedA});
        const Fd plain = udp_receiver(kFeedA, VethLab::kRxIp);
        in_sender(lab, [] { send_text(kFeedA, "normal again"); });
        std::uint8_t buf[64];
        std::size_t n = 0;
        for (const auto end = mono_ns() + 3'000'000'000; n == 0 && mono_ns() < end;)
            n = udp_recv(plain, buf, sizeof buf);
        EXPECT_EQ(text(buf, n), "normal again");
    });
}

TEST_F(Xdp, RefusesToPushOutAnotherProgram) {
    in_lab([](const VethLab&) {
        const XdpReceiver first({.interface = VethLab::kRx}, {kFeedA});
        EXPECT_THROW(XdpReceiver({.interface = VethLab::kRx}, {kFeedB}), std::system_error);
    });
}

TEST_F(Xdp, BadSetupIsAnError) {
    in_lab([](const VethLab&) {
        const std::string rx = VethLab::kRx;
        EXPECT_THROW(XdpReceiver({.interface = "nope"}, {kFeedA}), std::system_error);
        EXPECT_THROW(XdpReceiver({.interface = rx}, {}), std::invalid_argument);
        EXPECT_THROW(XdpReceiver({.interface = rx}, {{"0.0.0.0", 1}}), std::invalid_argument);
        EXPECT_THROW(XdpReceiver({.interface = rx}, {{"239.1.1.1", 0}}), std::invalid_argument);
        EXPECT_THROW(XdpReceiver({.interface = rx, .frames = 100}, {kFeedA}),
                     std::invalid_argument);
        EXPECT_THROW(XdpReceiver({.interface = rx, .queue = 99}, {kFeedA}), std::runtime_error);
    });
}

// The kernel can run a filter on a packet that we hand it. So the filter and the
// parser, written separately, can be compared on many damaged packets.
TEST_F(Xdp, FilterAgreesWithTheParser) {
    in_lab([](const VethLab&) {
        const Endpoint high{"239.192.0.200", 40000};  // top bit set in address and port
        const XdpReceiver rx({.interface = VethLab::kRx}, {kFeedA, kFeedB, high});
        const auto verdict = [&](const Bytes& f) {
            bpf_attr a = empty_bpf_attr();
            a.test.prog_fd = static_cast<std::uint32_t>(rx.program().get());
            a.test.data_in = bpf_ptr(f.data());
            a.test.data_size_in = static_cast<std::uint32_t>(f.size());
            if (bpf_call(BPF_PROG_TEST_RUN, a) != 0) throw_errno("BPF_PROG_TEST_RUN");
            return a.test.retval;
        };
        EXPECT_EQ(verdict(build({})), static_cast<unsigned>(XDP_REDIRECT));
        EXPECT_EQ(verdict(build({.to = kFeedB, .vlan = true, .options = 40})),
                  static_cast<unsigned>(XDP_REDIRECT));
        EXPECT_EQ(verdict(build({.to = high})), static_cast<unsigned>(XDP_REDIRECT));
        // Address of one feed with the port of the other is neither feed.
        EXPECT_EQ(verdict(build({.to = {kFeedA.ip, kFeedB.port}})),
                  static_cast<unsigned>(XDP_PASS));
        EXPECT_EQ(verdict(build({.fragment = 0x2000})), static_cast<unsigned>(XDP_PASS));

        const auto is_feed = [](const UdpFrame& u) {
            for (const Endpoint& e : {kFeedA, kFeedB})
                if (u.dst_port == e.port && u.dst_ip == ntohl(to_sockaddr(e).sin_addr.s_addr))
                    return true;
            return false;
        };
        std::mt19937 rng(30);
        int ours = 0;
        for (int i = 0; i < 20'000; ++i) {
            const Bytes f = damaged(rng);
            if (f.size() < kEthHeader) continue;  // the kernel does not test-run less
            UdpFrame u;
            const FrameStatus st = parse(f, u);
            const std::uint32_t v = verdict(f);
            if (st == FrameStatus::Ok) {
                ours += is_feed(u);
                ASSERT_EQ(v, static_cast<unsigned>(is_feed(u) ? XDP_REDIRECT : XDP_PASS)) << i;
            } else if (st == FrameStatus::NotIpv4 || st == FrameStatus::NotUdp ||
                       st == FrameStatus::Fragment) {
                ASSERT_EQ(v, static_cast<unsigned>(XDP_PASS)) << i;  // must not be stolen
            }
        }
        EXPECT_GT(ours, 1000);
    });
}

}  // namespace

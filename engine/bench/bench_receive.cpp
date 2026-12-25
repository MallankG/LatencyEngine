// The same UDP packets, received in two ways: a normal socket that we ask again
// and again (busy polling), and AF_XDP.
// Usage: bench_receive [receiver_cpu=1] [sender_cpu=2] [repeats=5]      (as root)
//
// Builds its own private network (see xdp_veth_lab.hpp), touches no real card.
#include <atomic>
#include <memory>
#include <thread>

#include "bench_util.hpp"
#include "le/net/xdp_receiver.hpp"
#include "le/net/xdp_veth_lab.hpp"

namespace {
using namespace le;
using namespace le::net;

const Endpoint kFeed{"239.192.0.1", 31001};
constexpr std::size_t kPayload = 128;  // a MoldUDP64 packet with two or three messages
constexpr std::uint64_t kWarm = 500;   // first packets of each run: sent, not timed

struct Stamp {
    std::uint64_t sequence, sent_at;
};

enum class Way { Socket, XdpBest, XdpGeneric };

// Both receivers behind one interface: poll(callback) returns packets handed over.
struct SocketReceiver {
    Fd fd = udp_receiver(kFeed, VethLab::kRxIp);
    template <class F>
    LE_INLINE std::size_t poll(F&& f) {
        std::uint8_t buf[2048];
        const std::size_t n = udp_recv(fd, buf, sizeof buf);
        if (n == 0) return 0;
        f(static_cast<const std::uint8_t*>(buf), n);
        return 1;
    }
};
XdpConfig xdp_config(Way w) {
    XdpConfig c;
    c.interface = VethLab::kRx;
    if (w == Way::XdpGeneric) c.first_try = XdpMode::GenericCopy;
    return c;
}

struct Sent {
    std::uint64_t packets = 0, ticks = 0;
};
// `gap` = ticks between two packets, 0 = as fast as possible.
Sent send_packets(std::uint64_t count, std::uint64_t gap) {
    const Fd fd = udp_sender(kFeed, VethLab::kTxIp);
    alignas(64) std::uint8_t buf[kPayload] = {};
    Sent s;
    const std::uint64_t start = ticks();
    std::uint64_t next = start;
    for (std::uint64_t i = 0; i < count; ++i) {
        while (ticks() < next) cpu_relax();
        const Stamp stamp{i, ticks()};
        std::memcpy(buf, &stamp, sizeof stamp);
        s.packets += ::send(fd.get(), buf, sizeof buf, 0) > 0;
        // If we fell behind, go on from now. Catching up would send a burst.
        next = std::max(next + gap, ticks());
    }
    s.ticks = ticks() - start;
    return s;
}

struct Result {
    Histogram latency;
    std::uint64_t sent = 0, received = 0, send_ticks = 0;
    std::vector<double> medians;  // one per run
};

template <class Receiver>
void stream(Receiver& rx, const VethLab& lab, Result& r, std::uint64_t count, std::uint64_t gap,
            int sender_cpu) {
    Sent sent;
    std::atomic<bool> done{false};
    std::thread sender([&] {
        lab.enter_sender();
        pin_this_thread(sender_cpu);
        sent = send_packets(count, gap);
        done.store(true, std::memory_order_release);
    });
    const auto h = std::make_unique<Histogram>();
    std::uint64_t received = 0, next_sequence = 0;
    bool sane = true;
    const auto on_payload = [&](const std::uint8_t* p, std::size_t n) {
        const std::uint64_t now = ticks();
        Stamp s;
        std::memcpy(&s, p, sizeof s);
        sane &= n == kPayload && s.sequence >= next_sequence && now >= s.sent_at;
        next_sequence = s.sequence + 1;
        ++received;
        if (s.sequence >= kWarm) h->record(now - s.sent_at);
    };
    const auto quiet = static_cast<std::uint64_t>(20e6 / ns_per_tick());
    for (std::uint64_t last = ticks();;) {  // until 20 ms of silence after the last send
        if (rx.poll(on_payload) != 0) {
            last = ticks();
        } else if (done.load(std::memory_order_acquire) && ticks() - last > quiet) {
            break;
        }
    }
    sender.join();
    bench::require(sane, "payloads intact, in order, and not from the future");
    r.latency.merge(*h);
    r.sent += sent.packets;
    r.send_ticks += sent.ticks;
    r.received += received;
    r.medians.push_back(static_cast<double>(h->quantile(0.5)) * ns_per_tick());
}

// What does taking one packet cost the RECEIVING core? Send a burst while the
// receiver looks away, then time how long it needs to empty the buffer.
template <class Receiver>
void drain(Receiver& rx, const VethLab& lab, bench::Runs& runs, int sender_cpu) {
    constexpr std::size_t kBurst = 2000;  // fits both the socket buffer and the ring
    std::thread([&] {
        lab.enter_sender();
        pin_this_thread(sender_cpu);
        send_packets(kBurst, 0);
    }).join();
    usleep(2000);
    std::uint64_t sum = 0;
    std::size_t got = 0;
    const std::uint64_t t0 = ticks_begin();
    while (const std::size_t n = rx.poll([&](const std::uint8_t* p, std::size_t) { sum += p[0]; }))
        got += n;
    const std::uint64_t t = ticks_end() - t0;
    bench::keep(sum);
    bench::require(got == kBurst, "the whole burst fits the buffer");
    runs.add(t, got);
}

void print_result(const char* name, const Result& r) {
    const auto q = [&](double x) {
        return static_cast<double>(r.latency.quantile(x)) * ns_per_tick() / 1000;
    };
    const auto [lo, hi] = std::minmax_element(r.medians.begin(), r.medians.end());
    const double seconds = static_cast<double>(r.send_ticks) * ns_per_tick() / 1e9;
    std::printf("%-20s %8.1f %8.1f %7.3f%% %7.2f %7.2f %7.2f %8.2f %9.1f   %.2f-%.2f\n", name,
                static_cast<double>(r.sent) / seconds / 1000,
                static_cast<double>(r.received) / seconds / 1000,
                100.0 * static_cast<double>(r.sent - r.received) / static_cast<double>(r.sent),
                q(0.5), q(0.9), q(0.99), q(0.999), q(1.0), *lo / 1000, *hi / 1000);
}

int run(int argc, char** argv) {
    const int cpu = bench::arg_int(argc, argv, 1, 1), sender_cpu = bench::arg_int(argc, argv, 2, 2);
    const int repeats = std::max(1, bench::arg_int(argc, argv, 3, 5));
    std::unique_ptr<VethLab> lab;
    std::string mode;
    try {
        lab = std::make_unique<VethLab>();
        mode = to_string(XdpReceiver(xdp_config(Way::XdpBest), {kFeed}).mode());
    } catch (const std::exception& e) {
        // Not an error: bench.sh also runs on machines where this is forbidden.
        std::printf("bench_receive skipped, it needs root and AF_XDP: %s\n", e.what());
        return 0;
    }
    bench::print_env("bench_receive", cpu);
    std::printf(
        "sender on cpu %d, %zu-byte payload, %d interleaved repeats\n"
        "best AF_XDP mode on this card: %s\n\n"
        "The \"card\" is a veth pair: a cable made of software. The sender still goes\n"
        "through its whole kernel stack, and the SENDER's core also runs the kernel's\n"
        "receive work. No hardware, no DMA, no interrupt. This compares two ways to\n"
        "pick up a packet from the kernel. It says nothing about a real network card.\n\n",
        sender_cpu, kPayload, repeats, mode.c_str());

    const std::string best = "AF_XDP " + mode.substr(0, mode.find(','));
    const std::vector<std::pair<Way, std::string>> ways = [&] {
        std::vector<std::pair<Way, std::string>> w{{Way::Socket, "UDP socket"},
                                                   {Way::XdpBest, best}};
        if (mode != to_string(XdpMode::GenericCopy))
            w.push_back({Way::XdpGeneric, "AF_XDP generic"});
        return w;
    }();
    // Opens a fresh receiver, so that no filter is attached during socket runs.
    const auto with_receiver = [&](Way w, const auto& body) {
        if (w == Way::Socket) {
            SocketReceiver rx;
            body(rx);
        } else {
            XdpReceiver rx(xdp_config(w), {kFeed});
            body(rx);
            bench::require(rx.stats().fallback == 0, "all packets came through the AF_XDP ring");
        }
    };

    struct Load {
        const char* name;
        std::uint64_t per_second, packets;
    };
    for (const Load& load :
         {Load{"10,000 packets/s", 10'000, 10'000}, Load{"100,000 packets/s", 100'000, 50'000},
          Load{"as fast as one sender can", 0, 300'000}}) {
        const auto gap = load.per_second == 0
                             ? 0
                             : static_cast<std::uint64_t>(
                                   1e9 / static_cast<double>(load.per_second) / ns_per_tick());
        std::vector<std::unique_ptr<Result>> results;
        for (std::size_t i = 0; i < ways.size(); ++i) results.push_back(std::make_unique<Result>());
        for (int k = 0; k < repeats; ++k)
            for (std::size_t i = 0; i < ways.size(); ++i)
                with_receiver(ways[i].first, [&](auto& rx) {
                    stream(rx, *lab, *results[i], load.packets, gap, sender_cpu);
                });
        std::printf("%s\n%-20s %8s %8s %8s %7s %7s %7s %8s %9s   %s\n", load.name,
                    "one-way latency (us)", "k sent/s", "k recv/s", "lost", "p50", "p90", "p99",
                    "p99.9", "max", "p50 of each run");
        for (std::size_t i = 0; i < ways.size(); ++i)
            print_result(ways[i].second.c_str(), *results[i]);
        std::printf("\n");
    }

    std::vector<bench::Runs> drains(ways.size());
    for (int k = 0; k < repeats * 4; ++k)
        for (std::size_t i = 0; i < ways.size(); ++i)
            with_receiver(ways[i].first, [&](auto& rx) { drain(rx, *lab, drains[i], sender_cpu); });
    std::printf("Receiving core only: empty a buffer of 2000 waiting packets\n");
    bench::Runs::print_header();
    for (std::size_t i = 0; i < ways.size(); ++i) drains[i].print_row(ways[i].second.c_str());
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "bench_receive: %s\n", e.what());
        return 1;
    }
}

// Random market participants. They give the market maker somebody to trade with
// and measure how long the exchange takes to answer an order.
#include <chrono>
#include <memory>
#include <random>
#include <thread>

#include "login.hpp"
#include "le/common/clock.hpp"
#include "le/common/histogram.hpp"
#include "le/common/thread.hpp"
#include "le/net/order_entry.hpp"

namespace {
using namespace le;
using app::ull;

template <class Client>
struct Participant {
    Client client;
    std::vector<OrderId> resting;
    void forget(OrderId id) {
        for (auto& r : resting)
            if (r == id) {
                r = resting.back();
                resting.pop_back();
                return;
            }
    }
};
struct Totals {
    std::uint64_t adds = 0, takes = 0, cancels = 0, fills = 0, rejects = 0;
};
}  // namespace

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Load generator: random traders sending orders over TCP.");
        const auto exchange = app::parse_endpoints(
            args.str("tcp", "127.0.0.1:31000", "exchange order entry; of a cluster: all copies, with commas"));
        const double rate = args.num("rate", 20'000.0, "messages per second over all clients");
        const double seconds = args.num("seconds", 5.0, "how long to send");
        const auto clients = args.num("clients", 4U, "TCP connections (the exchange allows 16)");
        const auto account = args.num("account", OwnerId{100}, "account of the first client, the next has +1, ...");
        const std::string accounts = args.str("accounts", "", "file with their secrets, as for le_exchange");
        const auto symbols = args.num("symbols", 1U, "trade the first n symbols of the exchange");
        const auto max_resting = args.num("resting", 500U, "orders each client leaves in the book");
        const auto seed = args.num("seed", std::uint64_t{1}, "random seed");
        const double linger =
            args.num("linger", 0.0, "stay connected this long afterwards, leaving orders in the book");
        const int cpu = args.num("cpu", -1, "pin to this core (-1 = do not pin)");
        args.done();
        if (!(rate > 0) || clients == 0 || symbols == 0 || symbols > 65'534)
            args.fail("--rate, --clients and --symbols must be above 0");

        app::stop_on_signals();
        return app::with_client(exchange, [&]<class Client>(const typename Client::Address& at) {
            using Person = Participant<Client>;
            std::vector<std::unique_ptr<Person>> people;
            for (unsigned i = 0; i < clients; ++i) {
                people.push_back(std::make_unique<Person>());
                people.back()->client = Client(at, app::find_login(accounts, account + i));
            }
            for (auto& p : people)
                app::finish_login(p->client, [&](const net::ExecReport& r) {
                    if (r.kind == net::ExecKind::OrderStatus) p->resting.push_back(r.order_id);
                });
            if (!pin_this_thread(cpu)) std::fprintf(stderr, "warning: cannot pin to cpu %d\n", cpu);

            std::mt19937_64 rng(seed);
            const auto below = [&](std::uint64_t n) { return rng() % n; };
            const auto unit = [&] { return static_cast<double>(rng() >> 11) * 0x1.0p-53; };
            std::vector<Price> mid(symbols, 1'500'000);  // $150.00, then a random walk
            Totals total;
            auto round_trip = std::make_unique<Histogram>();
            auto late = std::make_unique<Histogram>();

            const auto poll_replies = [&](Person& p) {
                p.client.poll([&](const net::ExecReport& r) {
                    const std::uint64_t now = ticks();
                    switch (r.kind) {
                        case net::ExecKind::Accepted:
                            round_trip->record(now - r.token);  // token = when we sent it
                            p.resting.push_back(r.order_id);
                            break;
                        case net::ExecKind::Fill:
                            ++total.fills;
                            if (r.leaves == 0) p.forget(r.order_id);
                            break;
                        case net::ExecKind::Canceled:
                            if (r.reason == Reason::UserRequest) round_trip->record(now - r.token);
                            else p.forget(r.order_id);
                            break;
                        case net::ExecKind::Rejected: ++total.rejects; break;
                        default: break;  // we never replace, and are not the operator
                    }
                });
            };
            const auto act = [&](Person& p) {
                if (!p.resting.empty() && (p.resting.size() >= max_resting || unit() < 0.30)) {
                    const OrderId id = p.resting[below(p.resting.size())];
                    p.forget(id);
                    ++total.cancels;
                    p.client.send_cancel(ticks(), id);
                    return;
                }
                const auto s = static_cast<SymbolId>(below(symbols));
                const Side side = below(2) ? Side::Buy : Side::Sell;
                const Price sign = side == Side::Buy ? 1 : -1;
                if (below(500) == 0) mid[s] += below(2) ? kPennyTick : -kPennyTick;
                const Qty qty = 100 * static_cast<Qty>(1 + below(5));
                if (unit() < 0.20) {  // cross the spread: this is who the market maker trades with
                    ++total.takes;
                    p.client.send_new(ticks(), s, side, OrdType::Ioc, qty, mid[s] + sign * 5 * kPennyTick);
                    return;
                }
                int away = 1;  // most orders sit close to the middle, a few far away
                while (away < 50 && unit() < 0.8) ++away;
                ++total.adds;
                p.client.send_new(ticks(), s, side, OrdType::Limit, qty, mid[s] - sign * away * kPennyTick);
            };

            // "Open loop": orders are due at fixed times, no matter how slow the
            // answers are. Waiting for each answer first would send less exactly when
            // the exchange is slow, and hide the slowness (coordinated omission).
            const double interval = 1e9 / rate / ns_per_tick();
            const std::uint64_t t0 = ticks();
            const auto end = t0 + static_cast<std::uint64_t>(seconds * 1e9 / ns_per_tick());
            std::uint64_t sent = 0;
            bool alive = true;
            while (!app::stopping() && alive) {
                const std::uint64_t now = ticks();
                if (now >= end) break;
                const auto due = t0 + static_cast<std::uint64_t>(static_cast<double>(sent) * interval);
                if (now >= due) {
                    late->record(now - due);
                    act(*people[below(people.size())]);
                    ++sent;
                }
                for (auto& p : people) {
                    poll_replies(*p);
                    alive &= p->client.connected();
                }
            }
            const double ran = static_cast<double>(ticks() - t0) * ns_per_tick() / 1e9;
            const std::uint64_t drain_until = mono_ns() + 200'000'000;
            while (alive && mono_ns() < drain_until)
                for (auto& p : people) poll_replies(*p);

            std::printf("\n--- load generator%s ---\n", alive ? "" : " (CONNECTION LOST)");
            std::printf("sent %llu in %.2f s (%.0f/s): %llu adds, %llu immediate-or-cancel, %llu cancels\n",
                        ull(sent), ran, static_cast<double>(sent) / ran, ull(total.adds),
                        ull(total.takes), ull(total.cancels));
            std::printf("fills %llu, rejects %llu (mostly cancels of orders that just filled)\n\n",
                        ull(total.fills), ull(total.rejects));
            if constexpr (std::is_same_v<Client, cluster::ClusterClient>) {
                std::uint64_t switches = 0, again = 0;
                for (auto& p : people) switches += p->client.switches(), again += p->client.sent_again();
                std::printf("changed to another copy %llu times, sent %llu requests again\n\n", ull(switches), ull(again));
            }
            Histogram::print_header();
            round_trip->print_row("order sent -> reply received", ns_per_tick());
            late->print_row("order sent later than planned", ns_per_tick());
            std::fflush(stdout);
            // Leaving cancels our orders. Until then the book stays as it is.
            const std::uint64_t leave_at = mono_ns() + static_cast<std::uint64_t>(linger * 1e9);
            for (bool here = alive; here && !app::stopping() && mono_ns() < leave_at;) {
                for (auto& p : people) {
                    poll_replies(*p);
                    here &= p->client.connected();
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return alive ? 0 : 1;
        });
    });
}

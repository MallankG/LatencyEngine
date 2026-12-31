// The market maker as a program. Needs a running le_exchange.
#include <chrono>
#include <optional>
#include <thread>

#include "login.hpp"
#include "le/common/thread.hpp"
#include "le/trading/trader.hpp"

using app::ull;

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Market maker: rebuilds the book from the feed and quotes one stock.");
        le::TraderConfig cfg;
        const auto orders = app::parse_endpoints(
            args.str("tcp", "127.0.0.1:31000", "exchange order entry; of a cluster: all copies, with commas"));
        const auto retransmit =
            app::parse_endpoints(args.str("retransmit", "127.0.0.1:31003", "exchange retransmit address; also a list"));
        cfg.feed_a = le::net::parse_endpoint(args.str("feed-a", "239.192.0.1:31001", "market data feed A"));
        cfg.feed_b = le::net::parse_endpoint(args.str("feed-b", "239.192.0.2:31002", "market data feed B"));
        cfg.interface_ip = args.str("interface", "127.0.0.1", "local IP of the multicast network card");
        cfg.xdp_interface = args.str("xdp", "", "network card to read the feeds from with AF_XDP, e.g. eth0 (needs root)");
        if (const auto from = args.str("snapshot", "", "le_snapshot address, for joining late, e.g. 127.0.0.1:31004"); !from.empty())
            cfg.snapshot = le::net::parse_endpoint(from);
        const auto account = args.num("account", le::OwnerId{1}, "account id");
        const std::string accounts = args.str("accounts", "", "file with the line of that account");
        cfg.symbol = args.str("symbol", "AAPL", "stock to trade");
        cfg.max_orders = args.num("max-orders", cfg.max_orders, "resting orders over all symbols");
        cfg.maker.quote_qty = args.num("qty", cfg.maker.quote_qty, "shares per quote");
        cfg.maker.half_spread =
            args.num("half-spread", cfg.maker.half_spread, "distance from fair price, 1/10000 dollar");
        cfg.maker.skew_per_100 =
            args.num("skew", cfg.maker.skew_per_100, "quote shift per 100 shares held, 1/10000 dollar");
        cfg.maker.max_position =
            args.num("max-position", cfg.maker.max_position, "strategy stops adding beyond this");
        cfg.risk.max_order_qty = args.num("risk-max-qty", cfg.risk.max_order_qty, "risk: shares per order");
        cfg.risk.max_position =
            args.num("risk-max-position", cfg.risk.max_position, "risk: position incl. open orders");
        cfg.risk.collar = args.num("risk-collar", cfg.risk.collar, "risk: distance from reference price");
        cfg.risk.messages_per_second =
            args.num("risk-rate", cfg.risk.messages_per_second, "risk: messages per second");
        cfg.risk.burst = args.num("risk-burst", cfg.risk.burst, "risk: messages back to back");
        const int cpu = args.num("cpu", -1, "pin the hot thread to this core (-1 = do not pin)");
        const double seconds = args.num("seconds", 0.0, "stop by itself after this long (0 = never)");
        args.done();
        if (!(cfg.risk.messages_per_second > 0)) args.fail("--risk-rate must be above 0");

        cfg.login = app::find_login(accounts, account);
        app::stop_on_signals();
        return app::with_client(orders, [&]<class Client>(const typename Client::Address& at) {
            auto trader = std::make_unique<le::BasicTrader<Client>>(cfg);
            for (int tries = 0;; ++tries) {  // the exchange may still be starting
                try {
                    trader->connect(at, retransmit);
                    break;
                } catch (const std::system_error&) {
                    if (tries == 50 || app::stopping()) throw;
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
            if (!le::pin_this_thread(cpu)) std::fprintf(stderr, "warning: cannot pin to cpu %d\n", cpu);
            (void)le::lock_memory();
            std::printf("trader: quoting %s\n", cfg.symbol.c_str());
            std::fflush(stdout);

            bool told = false;
            const std::uint64_t t0 = le::ticks();
            const auto run_ticks = static_cast<std::uint64_t>(seconds * 1e9 / le::ns_per_tick());
            while (!app::stopping() && trader->connected() && !trader->session_over() &&
                   (run_ticks == 0 || le::ticks() - t0 < run_ticks)) {
                if (!trader->poll()) le::cpu_relax();
                if (!told && trader->halt_reason()) {
                    told = true;
                    std::fprintf(stderr, "trader: STOPPED QUOTING: %s\n", trader->halt_reason());
                }
            }
            if (trader->orders().login_reject() != le::net::LoginReject::None)
                throw std::runtime_error(std::string("login failed: ") + trader->orders().why_disconnected());
            const char* why = !trader->connected()     ? trader->orders().why_disconnected()
                              : trader->session_over() ? "exchange closed"
                                                       : "stopped";
            const bool confirmed = trader->shutdown();
            const char* quotes =
                !trader->connected() ? "unknown, connection lost; exchange cancels on disconnect"
                : confirmed          ? "all cancelled"
                                     : "NOT confirmed cancelled";

            const auto& s = trader->stats();
            std::printf("\n--- trader (%s) ---\nquotes: %s\n", why, quotes);
            if (trader->halt_reason()) std::printf("STOPPED QUOTING: %s\n", trader->halt_reason());
            std::printf("feed: %llu packets (%llu duplicates), %llu gaps, %llu retransmit requests%s\n",
                        ull(s.packets), ull(s.duplicates), ull(s.gaps), ull(s.retransmit_requests),
                        trader->receiver().in_gap() ? ", STILL MISSING DATA" : "");
            if (const auto* x = trader->xdp())
                std::printf("AF_XDP (%s): %llu packets, %llu through the normal socket, %llu dropped\n",
                            le::net::to_string(x->mode()), ull(x->stats().packets),
                            ull(x->stats().fallback), ull(x->stats().dropped));
            if (cfg.snapshot)
                std::printf("joined with a snapshot of %llu messages%s\n", ull(s.snapshot_messages),
                            s.snapshot_messages ? "" : " (NOT AVAILABLE: used retransmission)");
            std::printf("orders: %llu new, %llu replace, %llu cancel, %llu rejected\n", ull(s.news),
                        ull(s.replaces), ull(s.cancels), ull(s.rejects));
            for (std::size_t i = 1; i < le::kRiskResults; ++i)
                if (s.risk[i])
                    std::printf("risk refused %llu: %s\n", ull(s.risk[i]),
                                le::risk_name(static_cast<le::RiskResult>(i)));
            std::printf("fills: %llu (%llu shares), position %lld, profit $%.2f (simulated, at mid)\n\n",
                        ull(s.fills), ull(s.shares), static_cast<long long>(trader->position()),
                        static_cast<double>(trader->pnl()) / 10'000);
            le::Histogram::print_header();
            trader->packet_to_decision().print_row("packet received -> decision", le::ns_per_tick());
            trader->packet_to_sent().print_row("packet received -> order sent", le::ns_per_tick());
            if (trader->gap_time().count() != 0)
                trader->gap_time().print_row("messages missing -> repaired", le::ns_per_tick());
            return 0;
        });
    });
}

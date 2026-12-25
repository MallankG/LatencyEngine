// The exchange as a program. Ctrl-C stops it and prints what it measured.
#include <chrono>

#include "app.hpp"
#include "le/exchange/exchange.hpp"

using app::ull;

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Mini stock exchange: TCP order entry, ITCH over MoldUDP64.");
        le::ExchangeConfig cfg;
        cfg.tcp = le::net::parse_endpoint(args.str("tcp", "127.0.0.1:31000", "order entry address"));
        cfg.feed_a = le::net::parse_endpoint(args.str("feed-a", "239.192.0.1:31001", "market data feed A"));
        cfg.feed_b = le::net::parse_endpoint(args.str("feed-b", "239.192.0.2:31002", "market data feed B"));
        cfg.retransmit = le::net::parse_endpoint(
            args.str("retransmit", "127.0.0.1:31003", "UDP address that answers gap requests"));
        cfg.interface_ip = args.str("interface", "127.0.0.1", "local IP of the multicast network card");
        cfg.symbols = app::split(args.str("symbols", "AAPL,MSFT,NVDA,AMZN", "comma separated tickers"), ',');
        cfg.max_orders = args.num("max-orders", cfg.max_orders, "resting orders over all symbols");
        cfg.max_open_per_session =
            args.num("max-open", cfg.max_open_per_session, "open orders per client");
        cfg.history_messages =
            args.num("history", cfg.history_messages, "messages kept for retransmission (power of 2)");
        cfg.journal_path = args.str("journal", "", "write every command to this NEW file");
        cfg.journal_capacity =
            args.num("journal-capacity", cfg.journal_capacity, "commands the journal can hold; the last --max-orders are kept for cancels");
        cfg.drop_a_every = args.num("drop-a", 0U, "chaos test: lose every n-th packet on feed A");
        cfg.drop_b_every = args.num("drop-b", 0U, "chaos test: lose every n-th packet on feed B");
        cfg.io_cpu = args.num("io-cpu", -1, "pin the IO thread to this core (-1 = do not pin)");
        cfg.match_cpu = args.num("match-cpu", -1, "pin the matching thread to this core");
        const double seconds = args.num("seconds", 0.0, "stop by itself after this long (0 = never)");
        args.done();

        app::stop_on_signals();
        le::Exchange ex(cfg);
        (void)le::lock_memory();
        ex.start();
        std::printf("exchange: orders on tcp %s:%u, feeds %s:%u and %s:%u, retransmit udp %u\n",
                    cfg.tcp.ip.c_str(), ex.tcp_port(), cfg.feed_a.ip.c_str(), cfg.feed_a.port,
                    cfg.feed_b.ip.c_str(), cfg.feed_b.port, ex.retransmit_port());
        std::fflush(stdout);
        const std::uint64_t t0 = le::mono_ns();
        while (!app::stopping() &&
               (seconds <= 0 || static_cast<double>(le::mono_ns() - t0) < seconds * 1e9))
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ex.stop();

        const auto& s = ex.io_stats();
        std::printf("\n--- exchange ---\n");
        std::printf("clients %llu (refused %llu, too slow %llu, protocol errors %llu)\n",
                    ull(s.sessions), ull(s.refused_sessions), ull(s.slow_consumers),
                    ull(s.protocol_errors));
        std::printf("commands %llu, reports %llu, journaled %llu\n", ull(s.commands),
                    ull(s.reports), ull(ex.journaled()));
        std::printf("market data: %llu messages in %llu packets (dropped on purpose: A %llu, B %llu)\n",
                    ull(s.messages), ull(s.packets), ull(s.dropped_a), ull(s.dropped_b));
        std::printf("retransmit: %llu requests, %llu messages\n", ull(s.retransmit_requests),
                    ull(s.retransmitted));
        std::printf("resting orders %u, state hash %016llx\n\n", ex.engine().pool().live(),
                    ull(ex.engine().state_hash()));
        le::Histogram::print_header();
        ex.match_latency().print_row("command -> all events queued", le::ns_per_tick());
        return 0;
    });
}

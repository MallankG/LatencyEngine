// The snapshot service as a program. Start it soon after le_exchange: it needs
// the feed from the beginning, or at least as far back as the exchange can repeat.
#include <chrono>
#include <thread>

#include "login.hpp"
#include "le/exchange/snapshot.hpp"

using app::ull;

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Snapshot service: sends all resting orders to late joiners.");
        le::SnapshotConfig cfg;
        cfg.tcp = le::net::parse_endpoint(args.str("tcp", "127.0.0.1:31004", "address for clients"));
        cfg.retransmit =
            app::parse_endpoints(args.str("retransmit", "127.0.0.1:31003", "exchange retransmit address; of a cluster: all copies, with commas"));
        cfg.feed_a = le::net::parse_endpoint(args.str("feed-a", "239.192.0.1:31001", "market data feed A"));
        cfg.feed_b = le::net::parse_endpoint(args.str("feed-b", "239.192.0.2:31002", "market data feed B"));
        cfg.interface_ip = args.str("interface", "127.0.0.1", "local IP of the multicast network card");
        cfg.max_orders = args.num("max-orders", cfg.max_orders, "resting orders over all symbols");
        args.done();

        app::stop_on_signals();
        le::SnapshotServer server(cfg);
        std::printf("snapshot: tcp %s:%u\n", cfg.tcp.ip.c_str(), server.tcp_port());
        std::fflush(stdout);
        bool told = false;
        while (!app::stopping()) {
            // Not a latency race: sleep when idle and leave the core to others.
            if (!server.poll()) std::this_thread::sleep_for(std::chrono::microseconds(100));
            if (!told && server.broken()) {
                told = true;
                std::fprintf(stderr, "snapshot: book is wrong, refusing clients. Raise --max-orders?\n");
            }
        }
        const auto& s = server.stats();
        std::printf("\n--- snapshot service ---\nclients %llu (served %llu, refused %llu, cut off %llu), "
                    "%llu snapshots made, valid up to message %llu\n",
                    ull(s.clients), ull(s.served), ull(s.refused), ull(s.cut_off), ull(s.snapshots),
                    ull(server.expected() - 1));
        return 0;
    });
}

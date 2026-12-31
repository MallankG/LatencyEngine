// The exchange as a program. Ctrl-C stops it and prints what it measured.
#include <chrono>

#include "login.hpp"
#include "le/cluster/cluster_exchange.hpp"
#include "le/exchange/exchange.hpp"

using app::ull;

namespace {

// One copy of a cluster. Options that both kinds share are already in `one`.
struct ClusterOptions {
    std::vector<le::net::Endpoint> members;
    unsigned node = 0;
    bool wait_for_disk = false, create = false, accept_loss = false, spin = true;
    double election_min_ms = 150, election_max_ms = 300, heartbeat_ms = 30;
    double delay_us = 0, jitter_us = 0, loss = 0;
};
int run_copy(const le::ExchangeConfig& one, const ClusterOptions& o, double seconds) {
    using namespace le;
    cluster::ClusterExchangeConfig cfg;
    const auto ns = [](double v, double unit) { return static_cast<raft::Time>(v * unit); };
    cfg.members = o.members;
    cfg.node.raft.id = static_cast<raft::NodeId>(o.node);
    cfg.node.raft.election_min = ns(o.election_min_ms, 1e6);
    cfg.node.raft.election_max = ns(o.election_max_ms, 1e6);
    cfg.node.raft.heartbeat = ns(o.heartbeat_ms, 1e6);
    cfg.node.shared.symbols = one.symbols;
    cfg.node.shared.accounts = one.accounts;
    cfg.node.shared.max_orders = one.max_orders;
    cfg.node.shared.max_open_per_account = one.max_open_per_account;
    cfg.node.shared.journal_capacity = one.journal_capacity;
    cfg.node.shared.history_messages = one.history_messages;
    cfg.node.messages_per_second = one.messages_per_second;
    cfg.node.message_burst = one.message_burst;
    cfg.node.session_timeout_ms = one.session_timeout_ms;
    cfg.journal.path = one.journal_path;
    cfg.journal.wait_for_disk = o.wait_for_disk;
    cfg.journal.create = o.create;
    cfg.journal.accept_loss = o.accept_loss;
    cfg.tcp = one.tcp;
    cfg.retransmit = one.retransmit;
    cfg.feed_a = one.feed_a;
    cfg.feed_b = one.feed_b;
    cfg.interface_ip = one.interface_ip;
    cfg.heartbeat_ns = one.heartbeat_ns;
    cfg.drop_a_every = one.drop_a_every;
    cfg.drop_b_every = one.drop_b_every;
    cfg.trouble.delay = ns(o.delay_us, 1e3);
    cfg.trouble.jitter = ns(o.jitter_us, 1e3);
    cfg.trouble.loss = o.loss;
    cfg.spin = o.spin;

    cluster::ClusterExchange ex(cfg);
    (void)lock_memory();
    (void)pin_this_thread(one.io_cpu);
    std::printf("copy %u of %zu: orders on tcp %s:%u, retransmit udp %u, %llu entries in the journal%s\n", o.node,
                o.members.size(), one.tcp.ip.c_str(), ex.tcp_port(), ex.retransmit_port(), ull(ex.journal().last()),
                ex.journal().recovering() ? ". The newest ones may be MISSING: no vote until the leader has repeated them"
                                          : "");
    std::fflush(stdout);
    raft::Term led = 0, announced = 0;
    bool silent = ex.journal().recovering();
    const std::uint64_t t0 = mono_ns();
    while (!app::stopping() && (seconds <= 0 || static_cast<double>(mono_ns() - t0) < seconds * 1e9)) {
        if (!ex.poll() && o.spin) cpu_relax();
        const auto& raft = ex.node().raft();
        const raft::Term now = raft.leading() ? raft.term() : 0;
        const bool ready = ex.node().ready();
        if (LE_LIKELY(now == led && (!ready || announced == now) && silent == raft.recovering())) continue;
        if (now != led && led != 0) std::printf("copy %u no longer leads\n", o.node);
        if (ready && announced != now) {
            std::printf("copy %u leads in term %u, %llu entries agreed\n", o.node, now, ull(raft.commit()));
            announced = now;
        }
        if (silent && !raft.recovering()) std::printf("copy %u has everything again and votes\n", o.node);
        silent = raft.recovering();
        led = now;
        std::fflush(stdout);
    }

    const auto& n = ex.node().stats();
    const auto& io = ex.io_stats();
    const auto& peers = ex.peer_stats();
    std::printf("\n--- copy %u ---\n", o.node);
    std::printf("led %llu times, term %u, %llu entries, %llu agreed\n", ull(n.times_leader), ex.node().raft().term(),
                ull(ex.journal().last()), ull(ex.node().raft().commit()));
    std::printf("clients %llu (refused %llu, too slow %llu, silent %llu, protocol errors %llu), logins %llu\n",
                ull(io.sessions), ull(io.refused_sessions + n.refused_logins), ull(n.slow_consumers), ull(n.timeouts),
                ull(n.protocol_errors), ull(n.logins));
    std::printf("requests %llu (%llu came twice), reports %llu (%llu sent again)\n", ull(n.requests), ull(n.repeated),
                ull(n.reports), ull(n.resent_reports));
    std::printf("market data: %llu messages in %llu packets, %llu sent again on request\n", ull(io.messages),
                ull(io.packets), ull(io.retransmitted));
    std::printf("other copies: %llu messages out, %llu in, %llu refused, %llu lost on purpose. Disk: %llu waits\n",
                ull(peers.sent), ull(peers.received), ull(peers.refused + ex.strangers()), ull(peers.lost_on_purpose),
                ull(ex.journal().syncs()));
    std::printf("resting orders %u, state hash %016llx after %llu entries\n", ex.node().replica().engine().pool().live(),
                ull(ex.node().replica().hash()), ull(ex.node().replica().applied()));
    return 0;
}

}  // namespace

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
        const std::string accounts =
            args.str("accounts", "", "file with lines 'id name secret [operator]'; empty = let everybody in");
        cfg.max_open_per_account =
            args.num("max-open", cfg.max_open_per_account, "open orders per account");
        cfg.messages_per_second = args.num("rate-limit", cfg.messages_per_second,
                                           "messages per second and client, more has to wait (0 = no limit)");
        cfg.message_burst = args.num("rate-burst", cfg.message_burst, "messages allowed back to back");
        const std::string members = args.str("cluster", "",
            "cluster mode: UDP addresses of all copies, with commas, the same list for each copy");
        // A client notices a dead machine only by its silence, so a cluster is stricter.
        if (!members.empty()) cfg.session_timeout_ms = 1'000;
        cfg.session_timeout_ms =
            args.num("timeout-ms", cfg.session_timeout_ms, "cut off a client that is silent this long");
        cfg.history_messages =
            args.num("history", cfg.history_messages, "messages kept for retransmission (power of 2)");
        cfg.journal_path = args.str("journal", "", "write every command to this file, which must not exist yet");
        cfg.recover = args.num("recover", 0, "1 = go on from an existing journal (creates it if missing)") != 0;
        cfg.journal_capacity =
            args.num("journal-capacity", cfg.journal_capacity, "commands the journal can hold; the last --max-orders are kept for cancels");
        cfg.drop_a_every = args.num("drop-a", 0U, "chaos test: lose every n-th packet on feed A");
        cfg.drop_b_every = args.num("drop-b", 0U, "chaos test: lose every n-th packet on feed B");
        cfg.io_cpu = args.num("io-cpu", -1, "pin the IO thread to this core (-1 = do not pin)");
        cfg.match_cpu = args.num("match-cpu", -1, "pin the matching thread to this core");
        ClusterOptions copy;
        copy.node = args.num("node", 0U, "cluster: which one in the list this copy is, from 0");
        copy.wait_for_disk = args.num("wait-for-disk", 0, "cluster: 1 = confirm orders only when they are on the disk") != 0;
        copy.create = args.num("new-cluster", 0, "cluster: 1 = first start ever, make an empty journal") != 0;
        copy.accept_loss = args.num("accept-loss", 0,
            "cluster: 1 = all copies lost power, go on without orders that may be missing") != 0;
        copy.spin = args.num("spin", 1, "cluster: 0 = sleep when idle, for more copies than cores") != 0;
        copy.election_min_ms = args.num("election-min-ms", copy.election_min_ms, "cluster: silence before an election, at least");
        copy.election_max_ms = args.num("election-max-ms", copy.election_max_ms, "cluster: silence before an election, at most");
        copy.heartbeat_ms = args.num("heartbeat-ms", copy.heartbeat_ms, "cluster: the leader speaks at least this often");
        copy.delay_us = args.num("peer-delay-us", 0.0, "test: messages between copies take this much longer");
        copy.jitter_us = args.num("peer-jitter-us", 0.0, "test: and up to this much more, by chance");
        copy.loss = args.num("peer-loss", 0.0, "test: share of messages between copies that get lost");
        const double seconds = args.num("seconds", 0.0, "stop by itself after this long (0 = never)");
        args.done();
        if (cfg.session_timeout_ms < 100) args.fail("--timeout-ms must be at least 100");
        if (cfg.recover && cfg.journal_path.empty()) args.fail("--recover needs --journal");
        if (accounts.empty())
            std::fprintf(stderr,
                         "WARNING: no --accounts file. ANYBODY who can reach the order port can trade "
                         "under ANY account id.\n");
        else
            cfg.accounts = le::load_accounts(accounts);

        app::stop_on_signals();
        if (!members.empty()) {
            copy.members = app::parse_endpoints(members);
            if (cfg.journal_path.empty()) args.fail("--cluster needs --journal, one file for each copy");
            if (cfg.recover) args.fail("--recover is for a single exchange. A copy always goes on from its journal");
            if (copy.members.size() % 2 == 0)
                std::fprintf(stderr, "WARNING: an even number of copies survives no more failures than one copy less\n");
            if (!(copy.heartbeat_ms > 0 && copy.heartbeat_ms < copy.election_min_ms &&
                  copy.election_min_ms <= copy.election_max_ms))
                args.fail("needed: 0 < --heartbeat-ms < --election-min-ms <= --election-max-ms");
            return run_copy(cfg, copy, seconds);
        }
        le::Exchange ex(cfg);
        (void)le::lock_memory();
        ex.start();
        std::printf("exchange: orders on tcp %s:%u, feeds %s:%u and %s:%u, retransmit udp %u\n",
                    cfg.tcp.ip.c_str(), ex.tcp_port(), cfg.feed_a.ip.c_str(), cfg.feed_a.port,
                    cfg.feed_b.ip.c_str(), cfg.feed_b.port, ex.retransmit_port());
        if (const auto& r = ex.recovery(); r.done) {
            std::printf("recovered %llu commands: %u resting orders kept, %u cancelled (their owners "
                        "did not ask to keep them)\n",
                        ull(r.commands), r.kept, r.cancelled);
            if (!r.clean)
                std::printf("the last run did NOT stop properly; %llu damaged records were cut off\n",
                            ull(r.lost));
        }
        std::fflush(stdout);
        const std::uint64_t t0 = le::mono_ns();
        while (!app::stopping() &&
               (seconds <= 0 || static_cast<double>(le::mono_ns() - t0) < seconds * 1e9))
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ex.stop();

        const auto& s = ex.io_stats();
        std::printf("\n--- exchange ---\n");
        std::printf("clients %llu (refused %llu, too slow %llu, silent %llu, protocol errors %llu), "
                    "logins %llu (rejected %llu)\n",
                    ull(s.sessions), ull(s.refused_sessions), ull(s.slow_consumers), ull(s.timeouts),
                    ull(s.protocol_errors), ull(s.logins), ull(s.rejected_logins));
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

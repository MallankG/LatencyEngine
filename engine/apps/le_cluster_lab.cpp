// Experiments with a cluster of real programs on this computer.
//
//   --mode=kill       kills copies at random under load (SIGKILL), starts them again, and
//                     then compares every reply that every client got with the journals
//   --mode=election   the leader-crash test of the Raft paper (section 9.3): how long
//                     does it take until there is a new leader?
#include <dirent.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <random>
#include <thread>

#include "login.hpp"
#include "le/baseline/reference_replies.hpp"
#include "le/cluster/cluster_exchange.hpp"
#include "le/net/free_ports.hpp"
#include "le/net/gap_requests.hpp"

namespace {
using namespace le;
using app::ull;
using cluster::ClusterClient;

void sleep_us(std::uint64_t us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }

struct Folder {  // for the journals and logs of one run
    std::string path;
    bool keep = false;
    explicit Folder(const std::string& where) {
        std::string name = where + "/le_cluster_XXXXXX";
        if (mkdtemp(name.data()) == nullptr) net::throw_errno("cannot make a folder in " + where);
        path = name;
    }
    ~Folder() {
        std::error_code ignored;
        if (!keep) std::filesystem::remove_all(path, ignored);
    }
};

std::string join(const std::vector<net::Endpoint>& v) {
    std::string s;
    for (const auto& e : v) s += (s.empty() ? "" : ",") + e.ip + ":" + std::to_string(e.port);
    return s;
}

// Runs `what` in a new process. Nothing that is open here stays open there.
template <class F>
pid_t start_process(F&& what) {
    std::fflush(stdout);
    const pid_t pid = ::fork();
    if (pid < 0) net::throw_errno("fork");
    if (pid > 0) return pid;
    ::signal(SIGINT, SIG_DFL);
    if (DIR* open_files = ::opendir("/proc/self/fd")) {
        while (const dirent* e = ::readdir(open_files))
            if (const int fd = std::atoi(e->d_name); fd > 2 && fd != ::dirfd(open_files)) ::close(fd);
        ::closedir(open_files);
    }
    int code = 1;
    try {
        code = what();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "copy: %s\n", e.what());
    }
    std::fflush(stdout);
    ::_exit(code);
}

// ---------------- kill ----------------

struct KillOptions {
    std::string exchange, folder;
    unsigned copies = 3, clients = 4;
    double seconds = 10, rate = 5'000, kill_every_ms = 400;
    // A network between machines. On one computer the copies are so close together that a
    // kill almost never hits the moment when only the leader has an order.
    double delay_us = 500, jitter_us = 500, loss = 0.01;
    bool wait_for_disk = false;
    std::uint64_t seed = 1;
};

struct Person {
    std::unique_ptr<ClusterClient> client;
    OwnerId account = 0;
    std::uint64_t token = 0;
    std::vector<net::ExecReport> replies;
    std::vector<OrderId> resting;
    std::uint64_t last_reply = mono_ns(), longest_silence = 0;

    void poll() {
        client->poll([this](const net::ExecReport& r) {
            if (r.number == 0) return;
            const std::uint64_t now = mono_ns();
            longest_silence = std::max(longest_silence, now - last_reply);
            last_reply = now;
            replies.push_back(r);
            if (r.kind == net::ExecKind::Accepted) resting.push_back(r.order_id);
            const bool moved = r.kind == net::ExecKind::Replaced && r.new_order_id != r.order_id;
            if (r.kind == net::ExecKind::Canceled || (r.kind == net::ExecKind::Fill && r.leaves == 0) || moved)
                std::erase(resting, r.order_id);
            if (moved) resting.push_back(r.new_order_id);
        });
    }
};

// Listens to the market data from the first message to the last, like any receiver.
struct Listener {
    net::Fd a, b;
    net::GapRequests ask;
    net::MoldReceiver rx;
    std::vector<std::string> got;
    std::uint64_t last_new = mono_ns(), longest_silence = 0, other_sessions = 0, asked = 0;

    Listener(const std::vector<net::Endpoint>& feed, const std::vector<net::Endpoint>& retransmit)
        : a(net::udp_receiver(feed[0])), b(net::udp_receiver(feed[1])), ask(retransmit) {}
    void read(const net::Fd& fd) {
        std::uint8_t buf[2048];
        while (const std::size_t n = net::udp_recv(fd, buf, sizeof buf)) {
            const auto st = rx.on_packet(buf, n, [this](const std::uint8_t* m, std::size_t len) {
                got.emplace_back(reinterpret_cast<const char*>(m), len);
            });
            other_sessions += st == net::MoldStatus::WrongSession;
            if (st != net::MoldStatus::Delivered) continue;
            const std::uint64_t now = mono_ns();
            longest_silence = std::max(longest_silence, now - last_new);
            last_new = now;
        }
    }
    void poll() {
        read(a);
        read(b);
        if (rx.in_gap()) asked += ask.ask(rx, mono_ns(), 5'000'000);
        for (const net::Fd& fd : ask.sockets()) read(fd);
    }
};
struct Ignore {
    static void on_report(cluster::Account&, const net::ExecReport&) {}
};

int kill_test(const KillOptions& o) {
    Folder folder(o.folder);
    const auto peers = net::free_ports(o.copies, SOCK_DGRAM), orders = net::free_ports(o.copies, SOCK_STREAM),
               retransmit = net::free_ports(o.copies, SOCK_DGRAM);
    const auto feed = net::free_ports(2, SOCK_DGRAM);

    cluster::ReplicaConfig shared;  // as given to the programs below
    shared.symbols = {"AAPL", "MSFT"};
    shared.max_orders = 1U << 16;
    shared.journal_capacity = 1U << 21;
    {
        std::FILE* f = std::fopen((folder.path + "/accounts.txt").c_str(), "w");
        if (f == nullptr) net::throw_errno("accounts file");
        for (unsigned i = 1; i <= o.clients; ++i) std::fprintf(f, "%u c%u %s\n", i, i, net::kDemoSecret);
        std::fclose(f);
        shared.accounts = load_accounts(folder.path + "/accounts.txt");
    }

    std::vector<pid_t> pids(o.copies, 0);
    const auto log_of = [&](unsigned n) { return folder.path + "/copy" + std::to_string(n) + ".log"; };
    Listener listener(feed, retransmit);
    const auto start = [&](unsigned n, bool first) {
        const std::vector<std::string> words = {
            o.exchange, "--cluster=" + join(peers), "--node=" + std::to_string(n),
            "--tcp=" + join({orders[n]}), "--retransmit=" + join({retransmit[n]}),
            "--feed-a=" + join({feed[0]}), "--feed-b=" + join({feed[1]}),
            "--journal=" + folder.path + "/copy" + std::to_string(n) + ".journal",
            "--new-cluster=" + std::to_string(first), "--wait-for-disk=" + std::to_string(o.wait_for_disk),
            "--accounts=" + folder.path + "/accounts.txt", "--symbols=AAPL,MSFT",
            "--max-orders=" + std::to_string(shared.max_orders),
            "--journal-capacity=" + std::to_string(shared.journal_capacity), "--spin=0",
            "--peer-delay-us=" + std::to_string(o.delay_us), "--peer-jitter-us=" + std::to_string(o.jitter_us),
            "--peer-loss=" + std::to_string(o.loss)};
        pids[n] = start_process([&] {
            const std::string log = log_of(n);
            if (std::freopen(log.c_str(), "a", stdout) == nullptr || dup2(1, 2) < 0) return 1;
            std::vector<char*> argv;
            for (const std::string& w : words) argv.push_back(const_cast<char*>(w.c_str()));
            argv.push_back(nullptr);
            ::execv(argv[0], argv.data());
            std::perror(argv[0]);
            return 1;
        });
    };
    const auto stop = [&](unsigned n, int signal) {
        if (pids[n] == 0) return 0;
        ::kill(pids[n], signal);
        int status = 0;
        ::waitpid(pids[n], &status, 0);
        pids[n] = 0;
        return status;
    };
    struct Cleanup {
        std::function<void()> f;
        ~Cleanup() { f(); }
    } cleanup{[&] { for (unsigned n = 0; n < o.copies; ++n) stop(n, SIGKILL); }};
    for (unsigned n = 0; n < o.copies; ++n) start(n, true);

    std::vector<std::unique_ptr<Person>> people;
    for (unsigned i = 1; i <= o.clients; ++i) {
        people.push_back(std::make_unique<Person>());
        people.back()->account = i;
        // Half of them keep their orders. The others get them back within 5 seconds.
        people.back()->client = std::make_unique<ClusterClient>(
            orders, net::Credentials{.account = i, .secret = net::kDemoSecret, .keep_orders = i % 2 == 0});
        app::finish_login(*people.back()->client, [](const net::ExecReport&) {});
        people.back()->last_reply = mono_ns();
    }

    std::mt19937_64 rng(o.seed);
    const auto below = [&](std::uint64_t n) { return rng() % n; };
    const auto act = [&](Person& p) {
        ++p.token;
        if (p.resting.size() > 100 || (!p.resting.empty() && below(10) < 4)) {
            const OrderId id = p.resting[below(p.resting.size())];
            if (below(3) == 0)
                return p.client->send_replace(p.token, id, static_cast<Qty>(1 + below(300)),
                                              1'500'000 + kPennyTick * static_cast<Price>(below(20)));
            return p.client->send_cancel(p.token, id);
        }
        const Side side = below(2) ? Side::Buy : Side::Sell;
        return p.client->send_new(p.token, static_cast<SymbolId>(below(2)), side,
                                  below(5) == 0 ? OrdType::Ioc : OrdType::Limit, static_cast<Qty>(1 + below(300)),
                                  1'500'000 + kPennyTick * static_cast<Price>(below(20)), below(6) == 0 ? 10 : 0);
    };

    const auto ns = [](double ms) { return static_cast<std::uint64_t>(ms * 1e6); };
    std::vector<std::uint64_t> back_at(o.copies, 0);
    std::uint64_t kills = 0, leaders_killed = 0, stopped_market = 0, sent = 0;
    const std::uint64_t t0 = mono_ns(), end = t0 + ns(o.seconds * 1000);
    std::uint64_t next_kill = t0 + ns(300);
    std::uint64_t now = t0;
    const auto turn = [&] {
        now = mono_ns();
        for (unsigned n = 0; n < o.copies; ++n)
            if (pids[n] == 0 && now >= back_at[n]) start(n, false);
        listener.poll();
        for (auto& p : people) {
            p->poll();
            if (!p->client->connected())
                throw std::runtime_error("client " + std::to_string(p->account) + ": " + p->client->why_disconnected());
        }
    };
    while (now < end && !app::stopping()) {
        turn();
        while (static_cast<double>(sent) < static_cast<double>(now - t0) * o.rate / 1e9) {
            (void)act(*people[below(people.size())]);
            ++sent;
        }
        if (now >= next_kill) {
            next_kill = now + below(ns(2 * o.kill_every_ms));
            // Mostly one, and mostly the leader. Sometimes a majority at once: then the
            // market has to stop, and nothing may be lost all the same.
            const unsigned how_many = below(8) == 0 ? o.copies / 2 + 1 : 1;
            stopped_market += how_many > 1;
            for (unsigned k = 0; k < how_many; ++k) {
                const int leader = people[0]->client->copy();
                const auto n = k == 0 && leader >= 0 && below(4) != 0 ? static_cast<unsigned>(leader)
                                                                      : static_cast<unsigned>(below(o.copies));
                if (pids[n] == 0) continue;
                ++kills;
                leaders_killed += static_cast<int>(n) == leader;
                stop(n, SIGKILL);
                back_at[n] = mono_ns() + below(ns(below(2) ? 20 : 600));
            }
        }
        sleep_us(50);
    }

    // Peace. Everybody comes back, and every request gets its answer.
    for (auto& at : back_at) at = 0;
    const std::uint64_t limit = mono_ns() + 30'000'000'000ULL;
    const auto waiting = [&] {
        std::size_t n = 0;
        for (auto& p : people) n += p->client->session().waiting();
        return n;
    };
    while (waiting() != 0) {
        if (mono_ns() > limit) throw std::runtime_error("requests without an answer after the end");
        turn();
        sleep_us(100);
    }
    for (const std::uint64_t calm = mono_ns() + 1'000'000'000; mono_ns() < calm; sleep_us(100)) turn();
    for (unsigned n = 0; n < o.copies; ++n) ::kill(pids[n], SIGINT);  // at once, or there would be an election
    unsigned wrong = 0;
    const auto complain = [&](const std::string& what) {
        ++wrong;
        std::printf("WRONG: %s\n", what.c_str());
    };
    for (unsigned n = 0; n < o.copies; ++n)
        if (stop(n, SIGINT) != 0) complain("copy " + std::to_string(n) + " did not end properly");

    // 1. All copies have the same list.
    std::vector<std::vector<raft::Entry>> lists;
    for (unsigned n = 0; n < o.copies; ++n)
        lists.push_back(cluster::ClusterJournalFile(folder.path + "/copy" + std::to_string(n) + ".journal").entries);
    for (unsigned n = 1; n < o.copies; ++n)
        if (lists[n].size() != lists[0].size() ||
            std::memcmp(lists[n].data(), lists[0].data(), lists[0].size() * sizeof(raft::Entry)) != 0)
            complain("copy " + std::to_string(n) + " has another list than copy 0");
    // 2. All copies end in the same state. They print a hash of books, accounts, replies and feed.
    std::map<std::string, int> hashes;
    for (unsigned n = 0; n < o.copies; ++n) {
        std::FILE* f = std::fopen(log_of(n).c_str(), "r");
        char line[512], hash[64] = "none";
        while (f != nullptr && std::fgets(line, sizeof line, f) != nullptr)
            if (const char* at = std::strstr(line, "state hash ")) (void)std::sscanf(at, "state hash %60[0-9a-f]", hash);
        if (f != nullptr) std::fclose(f);
        ++hashes[hash];
    }
    if (hashes.size() != 1 || hashes.contains("none")) complain("the copies end in different states");
    // 3. The simple second engine gives exactly the replies that the clients got.
    ReferenceReplies expected(shared);
    for (const raft::Entry& e : lists[0]) expected.apply(e);
    std::uint64_t replies = 0, switches = 0, again = 0, silence = 0;
    for (auto& p : people) {
        const auto& want = expected.replies(p->account);
        replies += p->replies.size();
        switches += p->client->switches();
        again += p->client->sent_again();
        silence = std::max(silence, p->longest_silence);
        if (want.size() != p->replies.size() ||
            std::memcmp(want.data(), p->replies.data(), want.size() * sizeof want[0]) != 0)
            complain("client " + std::to_string(p->account) + " got other replies than the journal says (" +
                     std::to_string(p->replies.size()) + ", expected " + std::to_string(want.size()) + ")");
        // 4. Every request is in the list, once.
        std::vector<int> seen(p->token + 1);
        for (const raft::Entry& e : lists[0])
            if (e.request != 0 && e.command.owner == p->account && e.command.token <= p->token) {
                // Two leaders may both have put it in. Only the one with the next number counts.
                seen[e.command.token] += static_cast<std::uint64_t>(seen[e.command.token]) == 0;
            }
        for (std::uint64_t t = 1; t <= p->token; ++t)
            if (seen[t] != 1) {
                complain("client " + std::to_string(p->account) + ": request " + std::to_string(t) + " is missing");
                break;
            }
        if (expected.requests(p->account) != p->token) complain("a request did not count exactly once");
    }
    // 5. The market data went on: one session, every message once and in the right order.
    Ignore nobody;
    cluster::Replica<Ignore> replica(shared, nobody);
    for (const raft::Entry& e : lists[0]) replica.apply(e);
    const net::MoldHistory& feed_now = replica.history();
    if (listener.other_sessions != 0) complain("the feed changed its session name");
    if (feed_now.oldest() != 1) throw std::runtime_error("this run was too long to compare the whole feed");
    if (listener.got.size() != feed_now.next() - 1)
        complain("the feed gave " + std::to_string(listener.got.size()) + " messages, expected " +
                 std::to_string(feed_now.next() - 1));
    for (std::uint64_t i = 1; i < std::min<std::uint64_t>(feed_now.next(), listener.got.size() + 1); ++i)
        if (listener.got[i - 1].size() != feed_now[i].len ||
            std::memcmp(listener.got[i - 1].data(), feed_now[i].data, feed_now[i].len) != 0) {
            complain("message " + std::to_string(i) + " of the feed is wrong");
            break;
        }
    std::printf("killed %llu copies (%llu leaders, %llu times a majority at once) in %.0f s, %s the disk\n",
                ull(kills), ull(leaders_killed), ull(stopped_market), o.seconds,
                o.wait_for_disk ? "waiting for" : "not waiting for");
    std::printf("%llu requests, %llu replies, %llu entries. Clients changed copies %llu times and sent %llu requests again\n",
                ull(sent), ull(replies), ull(lists[0].size()), ull(switches), ull(again));
    std::printf("%llu messages of market data, all from one session, %llu requests for lost ones\n",
                ull(listener.got.size()), ull(listener.asked));
    std::printf("longest time without a reply: %.0f ms, without market data: %.0f ms\n",
                static_cast<double>(silence) / 1e6, static_cast<double>(listener.longest_silence) / 1e6);
    std::printf("%s\n", wrong == 0 ? "every reply and every message is right, every request counted once, all copies are equal"
                                   : "THE CLUSTER MADE MISTAKES");
    if (wrong != 0) {
        folder.keep = true;
        std::printf("journals and logs are in %s\n", folder.path.c_str());
    }
    return wrong == 0 && replies != 0 ? 0 : 1;
}

// ---------------- election ----------------

struct ElectionOptions {
    std::string folder;
    unsigned copies = 5, trials = 1000;
    double min_ms = 12, max_ms = 24, delay_us = 0;
    bool pre_vote = false, different_logs = true;
    std::uint64_t seed = 1;
};

struct alignas(64) Board {  // in shared memory: what a copy tells us about itself
    std::atomic<std::uint32_t> term{0};         // leads in this term, 0 = does not lead
    std::atomic<std::uint64_t> leads_since{0};  // CLOCK_MONOTONIC is the same in all processes
    std::atomic<std::uint64_t> ready_since{0};
    std::atomic<std::uint64_t> last{0}, applied{0}, elections{0};
    std::atomic<bool> no_entries{false};        // we tell it: entries do not reach you
};

int election_test(const ElectionOptions& o) {
    Folder folder(o.folder);
    const auto peers = net::free_ports(o.copies, SOCK_DGRAM), orders = net::free_ports(o.copies, SOCK_STREAM);
    void* shared = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (shared == MAP_FAILED) net::throw_errno("mmap");
    auto* board = new (shared) Board[raft::kMaxNodes];

    std::vector<pid_t> pids(o.copies, 0);
    const auto start = [&](unsigned n, bool first) {
        Board& b = board[n];
        b.term = 0;
        b.leads_since = b.ready_since = 0;
        b.last = b.applied = 0;
        pids[n] = start_process([&] {
            cluster::ClusterExchangeConfig cfg;
            cfg.members = peers;
            cfg.tcp = orders[n];
            cfg.feed_a = cfg.feed_b = {"127.0.0.1", 9};
            cfg.node.raft.id = static_cast<raft::NodeId>(n);
            cfg.node.raft.election_min = static_cast<raft::Time>(o.min_ms * 1e6);
            cfg.node.raft.election_max = static_cast<raft::Time>(o.max_ms * 1e6);
            cfg.node.raft.heartbeat = cfg.node.raft.election_min / 2;  // as in the paper
            cfg.node.raft.pre_vote = o.pre_vote;
            cfg.node.shared.max_orders = 1U << 14;
            cfg.node.shared.journal_capacity = 1U << 17;
            cfg.node.shared.history_messages = 1U << 14;
            cfg.journal.path = folder.path + "/copy" + std::to_string(n) + ".journal";
            cfg.journal.create = first;
            cfg.trouble.delay = static_cast<raft::Time>(o.delay_us * 1e3);
            cfg.trouble.no_entries = &b.no_entries;
            cfg.spin = false;  // more copies than cores
            cluster::ClusterExchange ex(cfg);
            for (;;) {
                (void)ex.poll();
                const raft::Term now = ex.node().leading() ? ex.node().raft().term() : 0;
                if (now != b.term.load(std::memory_order_relaxed)) {
                    if (now != 0) {
                        b.leads_since = mono_ns();
                        ++b.elections;
                    }
                    b.ready_since = 0;
                    b.term = now;
                }
                if (now != 0 && b.ready_since == 0 && ex.node().ready()) b.ready_since = mono_ns();
                b.last.store(ex.journal().last(), std::memory_order_relaxed);
                b.applied.store(ex.node().replica().applied(), std::memory_order_relaxed);
            }
            return 0;
        });
    };
    const auto stop = [&](unsigned n) {
        if (pids[n] == 0) return;
        ::kill(pids[n], SIGKILL);
        ::waitpid(pids[n], nullptr, 0);
        pids[n] = 0;
        board[n].term = 0;
    };
    struct Cleanup {
        std::function<void()> f;
        ~Cleanup() { f(); }
    } cleanup{[&] { for (unsigned n = 0; n < o.copies; ++n) stop(n); }};
    for (unsigned n = 0; n < o.copies; ++n) start(n, true);

    // Leading in the newest term, and ready. An old leader may not know yet that it is over.
    const auto leader = [&] {
        int best = -1;
        for (unsigned n = 0; n < o.copies; ++n)
            if (board[n].term != 0 && (best < 0 || board[n].term > board[best].term)) best = static_cast<int>(n);
        return best >= 0 && board[best].ready_since != 0 ? best : -1;
    };
    const auto wait_for = [&](const char* what, auto&& ok) {
        const std::uint64_t limit = mono_ns() + 20'000'000'000ULL;
        while (!ok()) {
            if (mono_ns() > limit || app::stopping()) throw std::runtime_error(std::string("waited in vain for ") + what);
            sleep_us(200);
        }
    };
    std::mt19937_64 rng(o.seed);
    struct Times {
        Histogram h;
        double sum = 0;
        void add(std::uint64_t ns) {
            h.record(ns);
            sum += static_cast<double>(ns);
        }
    } elected, usable;
    std::uint64_t extra_elections = 0;
    ClusterClient client(orders, {.account = 1, .keep_orders = true});
    const auto poll = [&] { client.poll([](const net::ExecReport&) {}); };
    for (unsigned trial = 0; trial < o.trials && !app::stopping(); ++trial) {
        int who = -1;
        wait_for("a cluster at rest", [&] {
            poll();
            who = leader();
            if (who < 0 || !client.ready()) return false;
            for (unsigned n = 0; n < o.copies; ++n)
                if (board[n].last != board[who].last || board[n].applied != board[who].applied) return false;
            return true;
        });
        // Different lengths, so that some copies cannot win: two of them miss the newest orders.
        if (o.different_logs) {
            for (unsigned k = 0; k < o.copies / 2; ++k) {
                unsigned n;
                do n = static_cast<unsigned>(rng() % o.copies);
                while (static_cast<int>(n) == who || board[n].no_entries);
                board[n].no_entries = true;
            }
            const std::uint64_t before = board[who].applied;
            for (int k = 0; k < 3; ++k)
                client.send_new(1, 0, Side::Buy, OrdType::Ioc, 1, 10'000);
            wait_for("three orders", [&] {
                poll();
                return board[who].applied >= before + 3 || leader() != who;
            });
        }
        // At any point of its heartbeat interval.
        sleep_us(rng() % static_cast<std::uint64_t>(o.min_ms * 500));
        who = leader();
        if (who < 0) {  // it was replaced at this very moment. Not what we want to measure
            for (unsigned n = 0; n < o.copies; ++n) board[n].no_entries = false;
            --trial;
            continue;
        }
        const raft::Term old_term = board[who].term;
        std::uint64_t elections = 0;
        for (unsigned n = 0; n < o.copies; ++n) elections += board[n].elections;
        const std::uint64_t t0 = mono_ns();
        stop(static_cast<unsigned>(who));
        // The dead one cannot fill the holes any more, so the block has done its work. The
        // new leader needs three copies that take its first entry.
        for (unsigned n = 0; n < o.copies; ++n) board[n].no_entries = false;
        std::uint64_t first = 0, ready = 0;
        wait_for("a new leader", [&] {
            for (unsigned n = 0; n < o.copies; ++n) {
                if (board[n].term <= old_term) continue;
                const std::uint64_t since = board[n].leads_since, use = board[n].ready_since;
                if (since > t0 && (first == 0 || since < first)) first = since;
                if (use > t0 && (ready == 0 || use < ready)) ready = use;
            }
            return ready != 0;
        });
        elected.add(first - t0);
        usable.add(ready - t0);
        for (unsigned n = 0; n < o.copies; ++n) extra_elections += board[n].elections;
        extra_elections -= elections + 1;
        start(static_cast<unsigned>(who), false);
    }
    std::printf("%u copies, waiting times %.0f to %.0f ms, heartbeat every %.0f ms, %.1f ms there and back%s, "
                "pre-vote %s\n",
                o.copies, o.min_ms, o.max_ms, o.min_ms / 2, 2 * o.delay_us / 1000,
                o.different_logs ? ", some copies lack entries" : "", o.pre_vote ? "on" : "off");
    const auto print = [](const char* name, const Times& t) {
        std::printf("%-34s %5llu trials  average %6.1f ms  half %6.1f  99%% %6.1f  longest %6.1f\n", name,
                    ull(t.h.count()), t.sum / static_cast<double>(std::max<std::uint64_t>(t.h.count(), 1)) / 1e6,
                    static_cast<double>(t.h.quantile(0.5)) / 1e6, static_cast<double>(t.h.quantile(0.99)) / 1e6,
                    static_cast<double>(t.h.max()) / 1e6);
    };
    print("crash -> new leader", elected);
    print("crash -> takes orders again", usable);
    std::printf("leaders voted out again before the next kill: %llu\n", ull(extra_elections));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Experiments with a cluster of real programs on this computer.");
        const std::string mode = args.str("mode", "kill", "kill or election");
        const std::string here = std::filesystem::path(argv[0]).parent_path().string();
        const auto seed = args.num("seed", std::uint64_t{1}, "random seed. Real programs do not repeat exactly, though");
        const std::string folder = args.str("folder", std::filesystem::temp_directory_path().string(),
                                            "where to put journals and logs; removed afterwards");
        const auto copies = args.num("copies", 0U, "programs in the cluster, 0 = 3 for kill, 5 for election");
        KillOptions k;
        k.seed = seed;
        k.folder = folder;
        k.exchange = args.str("exchange", (here.empty() ? "." : here) + "/le_exchange", "kill: the program to test");
        k.seconds = args.num("seconds", k.seconds, "kill: how long");
        k.rate = args.num("rate", k.rate, "kill: requests per second over all clients");
        k.kill_every_ms = args.num("kill-every-ms", k.kill_every_ms, "kill: average time between two kills");
        k.wait_for_disk = args.num("wait-for-disk", 0, "kill: 1 = copies confirm only what is on the disk") != 0;
        k.jitter_us = args.num("peer-jitter-us", k.jitter_us, "kill: and by up to this much more, by chance");
        k.loss = args.num("peer-loss", k.loss, "kill: share of messages between copies that get lost");
        const double delay = args.num("peer-delay-us", -1.0, "slow down each message between copies; -1 = 500 for kill, 0 for election");
        ElectionOptions e;
        e.seed = seed;
        e.folder = folder;
        e.trials = args.num("trials", e.trials, "election: leaders to kill");
        e.min_ms = args.num("election-min-ms", e.min_ms, "election: silence before an election, at least");
        e.max_ms = args.num("election-max-ms", e.max_ms, "election: at most");
        if (delay >= 0) k.delay_us = e.delay_us = delay;
        e.pre_vote = args.num("pre-vote", 0, "election: 1 = ask first whether one could win") != 0;
        e.different_logs = args.num("different-logs", 1, "election: 1 = some copies lack the newest entries") != 0;
        args.done();
        if (copies != 0) k.copies = e.copies = copies;
        if (k.copies < 3 || k.copies > raft::kMaxNodes) args.fail("--copies must be 3 to 7");
        app::stop_on_signals();
        if (mode == "kill") return kill_test(k);
        if (mode == "election") return election_test(e);
        args.fail("--mode must be kill or election");
    });
}

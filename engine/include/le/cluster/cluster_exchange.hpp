#pragma once
// One copy of a cluster exchange as a program: ClusterNode plus real sockets, a real
// file and a real clock. One thread does everything:
//
//   other copies (UDP) --+                          +--> other copies
//   clients (TCP) -------+--> ClusterNode.step() ---+--> market data (only the leader)
//   gap requests (UDP) --+                          +--> clients
//
// The single exchange has two threads, because sockets and matching can then overlap.
// Here every order waits for another machine anyway, and that takes a hundred times
// longer than matching. A second thread would add two hand-overs and save nothing.
#include <sys/epoll.h>

#include <algorithm>
#include <string>
#include <vector>

#include "le/cluster/cluster_journal.hpp"
#include "le/cluster/cluster_node.hpp"
#include "le/cluster/peer_net.hpp"
#include "le/common/clock.hpp"
#include "le/common/histogram.hpp"

namespace le::cluster {

struct ClusterExchangeConfig {
    std::vector<net::Endpoint> members;  // where the copies talk to each other, in the same order everywhere
    NodeConfig node;                     // raft.id = our place in `members`
    ClusterJournalConfig journal;        // node, cluster and capacity are filled in here
    net::Endpoint tcp{"127.0.0.1", 0};
    net::Endpoint retransmit{"127.0.0.1", 0};
    net::Endpoint feed_a{"239.192.0.1", 31001}, feed_b{"239.192.0.2", 31002};
    std::string interface_ip = "127.0.0.1";
    std::uint64_t heartbeat_ns = 100'000'000;  // on the market data feeds
    std::uint32_t drop_a_every = 0, drop_b_every = 0;
    PeerTrouble trouble;
    // False: sleep when there is nothing to do. For more copies than cores. Costs some
    // ten microseconds for every message.
    bool spin = true;
};

class ClusterExchange {
public:
    struct IoStats {
        std::uint64_t messages = 0, packets = 0, retransmit_requests = 0, retransmitted = 0;
        std::uint64_t sessions = 0, refused_sessions = 0;
    };

    explicit ClusterExchange(ClusterExchangeConfig cfg)
        : cfg_(filled_in(std::move(cfg))),
          journal_(cfg_.journal),
          peers_(cfg_.members, cfg_.node.raft.id, cfg_.trouble),
          listener_(net::tcp_listen(cfg_.tcp)),
          retransmit_(net::udp_receiver(cfg_.retransmit)),
          feed_a_(net::udp_sender(cfg_.feed_a, cfg_.interface_ip)),
          feed_b_(net::udp_sender(cfg_.feed_b, cfg_.interface_ip)),
          epoll_(epoll_create1(EPOLL_CLOEXEC)),
          node_(cfg_.node, journal_, *this, mono_ns()) {
        if (!epoll_) net::throw_errno("epoll_create1");
        if (cfg_.node.raft.max_entries > PeerNet::kMaxEntries)
            throw std::invalid_argument("too many entries for one packet");
        watch(listener_, kListenerKey);
        watch(retransmit_, kRetransmitKey);
        watch(peers_.socket(), kPeerKey);
    }
    ClusterExchange(const ClusterExchange&) = delete;
    ClusterExchange& operator=(const ClusterExchange&) = delete;

    std::uint16_t tcp_port() const { return net::local_port(listener_); }
    std::uint16_t retransmit_port() const { return net::local_port(retransmit_); }

    // One turn. Returns true if anything arrived.
    bool poll() {
        epoll_event ready[Node::kMaxSeats + 3];
        if (!cfg_.spin) doze();
        const int n = epoll_wait(epoll_.get(), ready, std::size(ready), 0);
        now_ = mono_ns();
        for (int i = 0; i < n; ++i) {
            const std::uint32_t key = ready[i].data.u32;
            if (LE_LIKELY(key == kPeerKey)) {
                (void)peers_.receive([this](const raft::Message& m, const raft::Entry* e) {
                    if (!node_.on_peer(m, e, now_)) warn_stranger();
                });
            } else if (key == kListenerKey) {
                accept_clients();
            } else if (key == kRetransmitKey) {
                serve_retransmits();
            } else {
                read_from(static_cast<int>(key));
            }
        }
        node_.step(now_);
        send_feed();  // before the replies: the feed never lags behind them
        send_replies();
        (void)peers_.send_late(now_);
        return n > 0;
    }

    // ---------------- called by ClusterNode ----------------

    LE_INLINE void send(const raft::Message& m, const raft::Entry* e) { peers_.send(m, e, now_); }
    WallClock wall() const noexcept {
        const std::uint64_t ns = clock_ns(CLOCK_REALTIME);
        return {ns / 1'000'000, ns % 86'400'000'000'000ULL};
    }

    using Node = ClusterNode<ClusterJournal, ClusterExchange>;
    const Node& node() const noexcept { return node_; }
    Node& node() noexcept { return node_; }
    const ClusterJournal& journal() const noexcept { return journal_; }
    const PeerNet::Stats& peer_stats() const noexcept { return peers_.stats(); }
    const IoStats& io_stats() const noexcept { return stats_; }
    std::uint64_t strangers() const noexcept { return strangers_; }

private:
    static constexpr std::uint32_t kListenerKey = 1000, kRetransmitKey = 1001, kPeerKey = 1002;

    static ClusterExchangeConfig filled_in(ClusterExchangeConfig c) {
        c.node.raft.nodes = static_cast<std::uint32_t>(c.members.size());
        // Never the same twice: two copies with the same dice would always stand for
        // election at the same moment.
        c.node.raft.seed = clock_ns(CLOCK_REALTIME) * (2U * c.node.raft.id + 1) + c.node.raft.id;
        c.trouble.seed = c.node.raft.seed ^ 0x5851F42D4C957F2DULL;
        c.journal.node = c.node.raft.id;
        c.journal.cluster = c.node.shared.fingerprint(c.node.raft.nodes);
        c.journal.capacity = c.node.shared.journal_capacity;
        return c;
    }
    void watch(const net::Fd& fd, std::uint32_t key) {
        epoll_event e{};
        e.events = EPOLLIN;
        e.data.u32 = key;
        if (epoll_ctl(epoll_.get(), EPOLL_CTL_ADD, fd.get(), &e) != 0) net::throw_errno("epoll_ctl");
    }
    // Sleeps until something arrives or the next deadline. Never long: a client can
    // have bytes left over from its last turn.
    void doze() {
        if (node_.behind()) return;
        const raft::Time now = mono_ns();
        raft::Time until = std::min(node_.raft().timer(), now + 1'000'000);
        if (const raft::Time late = peers_.send_late(now); late != 0) until = std::min(until, late);
        if (until <= now) return;
        pollfd p{epoll_.get(), POLLIN, 0};
        const timespec ts{0, static_cast<long>(until - now)};
        (void)::ppoll(&p, 1, &ts, nullptr);
    }
    LE_COLD void warn_stranger() {
        if (strangers_++ != 0) return;
        std::fprintf(stderr, "WARNING: a message from a copy with other settings (symbols, accounts, "
                             "--max-orders, --journal-capacity...) or damaged on the way\n");
    }

    // ---------------- clients ----------------

    void accept_clients() {
        for (;;) {
            net::Fd fd(::accept4(listener_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (!fd) return;
            const int seat = node_.connect();
            if (seat < 0) {
                ++stats_.refused_sessions;  // fd closes itself
                continue;
            }
            net::hint_option(fd, IPPROTO_TCP, TCP_NODELAY, 1);
            net::hint_busy_poll(fd);
            net::detect_dead_peer(fd);
            watch(fd, static_cast<std::uint32_t>(seat));
            clients_[static_cast<std::size_t>(seat)] = {std::move(fd), false};
            ++stats_.sessions;
        }
    }
    LE_INLINE void read_from(int seat) {
        Client& c = clients_[static_cast<std::size_t>(seat)];
        if (LE_UNLIKELY(!c.fd)) return;
        std::size_t got = 0;
        const bool alive = node_.input(seat).fill_from(c.fd, got);
        if (got != 0) node_.heard(seat);
        // What was sent before the hang-up still counts. epoll keeps telling us about the
        // closed socket, so we come back here until nothing complete is left.
        if (!alive) c.gone = true;
    }
    void send_replies() {
        for (int seat = 0; seat < Node::kMaxSeats; ++seat) {
            Client& c = clients_[static_cast<std::size_t>(seat)];
            if (!c.fd) continue;
            net::ByteBuffer& out = node_.output(seat);
            const bool broken = out.size() != 0 && !out.drain_to(c.fd);
            const bool finished = c.gone && net::next_frame(node_.input(seat)) != net::Frame::Ready;
            if (LE_LIKELY(!broken && !finished && !node_.wants_close(seat))) continue;
            // Closing with unread input makes TCP send a "reset", which can overtake our
            // last words. So read what is there first.
            std::uint8_t rest[4096];
            for (int i = 0; i < 16 && ::recv(c.fd.get(), rest, sizeof rest, 0) > 0; ++i) {}
            c = {};
            node_.disconnected(seat);
        }
    }

    // ---------------- market data ----------------

    // Only the leader sends. All copies number the same messages in the same way, so a
    // new leader goes on where the last one stopped, and receivers notice nothing but a
    // short silence.
    void send_feed() {
        if (!node_.feed_open()) {
            feed_term_ = 0;
            return;
        }
        if (LE_UNLIKELY(feed_term_ != node_.raft().term())) {
            feed_term_ = node_.raft().term();
            packetizer_ = net::MoldPacketizer(node_.replica().session(), node_.feed_next());
            next_beat_ = 0;
        }
        const auto put = [this](const std::uint8_t* p, std::size_t n) { send_packet(p, n); };
        if (node_.feed_waiting()) {
            node_.take_feed([&](std::uint64_t, const std::uint8_t* m, std::size_t len) {
                ++stats_.messages;
                packetizer_.add(m, len, put);
            });
            packetizer_.flush(put);
        }
        // The first one right away: it tells the receivers how far the feed goes, so they
        // notice at once what the old leader did not send any more.
        if (LE_UNLIKELY(now_ >= next_beat_)) packetizer_.control(0, put);
    }
    void send_packet(const std::uint8_t* p, std::size_t n) {
        ++stats_.packets;
        next_beat_ = now_ + cfg_.heartbeat_ns;
        if (LE_LIKELY(!cfg_.drop_a_every || stats_.packets % cfg_.drop_a_every != 0)) net::udp_send(feed_a_, p, n);
        if (LE_LIKELY(!cfg_.drop_b_every || stats_.packets % cfg_.drop_b_every != 0)) net::udp_send(feed_b_, p, n);
    }
    // Every copy answers, not only the leader: they all have the same messages.
    void serve_retransmits() {
        const auto& replica = node_.replica();
        for (int i = 0; i < 4; ++i) {  // bounded: a request storm must not starve orders
            std::uint8_t request[net::kMoldHeader];
            sockaddr_in from{};
            socklen_t from_len = sizeof from;
            const ssize_t n = ::recvfrom(retransmit_.get(), request, sizeof request, MSG_TRUNC,
                                         reinterpret_cast<sockaddr*>(&from), &from_len);
            if (n < 0) return;
            if (n != static_cast<ssize_t>(sizeof request) || !replica.day_open()) continue;
            const net::MoldHeader h = net::read_mold_header(request);
            const net::MoldHistory& history = replica.history();
            if (h.session != replica.session() || h.sequence < history.oldest() || h.sequence >= history.next())
                continue;
            ++stats_.retransmit_requests;
            const std::uint64_t count = std::min<std::uint64_t>(
                {h.count, net::MoldReceiver::kMaxRequest, history.next() - h.sequence});
            net::MoldPacketizer out(replica.session(), h.sequence);
            const auto put = [&](const std::uint8_t* p, std::size_t len) {
                (void)::sendto(retransmit_.get(), p, len, MSG_NOSIGNAL, net::as_sockaddr(from), from_len);
            };
            for (std::uint64_t s = h.sequence; s < h.sequence + count; ++s)
                out.add(history[s].data, history[s].len, put);
            out.flush(put);
            stats_.retransmitted += count;
        }
    }

    struct Client {
        net::Fd fd;
        bool gone = false;  // it hung up, but not everything it sent is done
    };

    const ClusterExchangeConfig cfg_;
    ClusterJournal journal_;
    PeerNet peers_;
    net::Fd listener_, retransmit_, feed_a_, feed_b_, epoll_;
    raft::Time now_ = mono_ns();
    Node node_;
    std::array<Client, Node::kMaxSeats> clients_;
    net::MoldPacketizer packetizer_{net::MoldSession{}};
    raft::Term feed_term_ = 0;  // the leadership the packetizer was made for
    raft::Time next_beat_ = 0;
    IoStats stats_;
    std::uint64_t strangers_ = 0;
};

}  // namespace le::cluster

#pragma once
// The messages between the copies of a cluster, over UDP. Raft expects a network that
// loses, repeats and reorders, so TCP's promises would be paid for and not used. And
// TCP would hold back new messages while it repeats an old one that nobody needs.
//
// One message is one packet: a 48-byte header and up to 20 entries of 64 bytes. That
// fits into one Ethernet frame.
//
// Between programs on one computer the network is far better than a real one. So this
// class can make it worse on purpose: slower, uneven, and with losses.
#include <sys/uio.h>

#include <array>
#include <atomic>
#include <queue>
#include <random>
#include <vector>

#include "le/net/socket.hpp"
#include "le/raft/types.hpp"

namespace le::cluster {

struct PeerTrouble {
    raft::Time delay = 0;   // ns, one way
    raft::Time jitter = 0;  // ns, up to this much more, by chance
    double loss = 0;        // share of messages that never arrive
    // If set and true: entries do not arrive, heartbeats do. Tests use it to let a copy
    // fall behind.
    const std::atomic<bool>* no_entries = nullptr;
    std::uint64_t seed = 1;
};

class PeerNet {
public:
    static constexpr std::size_t kMaxEntries = 20;
    static constexpr std::size_t kMaxPacket = sizeof(raft::Message) + kMaxEntries * sizeof(raft::Entry);
    static_assert(kMaxPacket <= 1472);  // 1500 minus the headers of IP and UDP

    struct Stats {
        std::uint64_t sent = 0, received = 0, refused = 0, lost_on_purpose = 0;
    };

    PeerNet(const std::vector<net::Endpoint>& members, raft::NodeId self, const PeerTrouble& trouble)
        : self_(self), trouble_(trouble), slow_(trouble.delay != 0 || trouble.jitter != 0), rng_(trouble.seed) {
        if (members.empty() || members.size() > raft::kMaxNodes || self >= members.size())
            throw std::invalid_argument("a cluster has 1 to 7 copies, numbered from 0");
        for (const net::Endpoint& e : members) address_.push_back(net::to_sockaddr(e));
        socket_ = net::udp_receiver(members[self]);
        net::hint_option(socket_, SOL_SOCKET, SO_SNDBUF, 4 << 20);
    }

    const net::Fd& socket() const noexcept { return socket_; }
    const Stats& stats() const noexcept { return stats_; }

    // `now` is only looked at when the network is slowed down.
    LE_INLINE void send(const raft::Message& m, const raft::Entry* entries, raft::Time now) {
        ++stats_.sent;
        if (LE_UNLIKELY(trouble_.loss > 0) && unit() < trouble_.loss) {
            ++stats_.lost_on_purpose;
            return;
        }
        if (LE_LIKELY(!slow_)) return put(m, entries);
        Late l;
        l.due = now + trouble_.delay + (trouble_.jitter ? rng_() % trouble_.jitter : 0);
        l.order = ++order_;
        l.m = m;
        if (entries != nullptr) std::copy_n(entries, m.count, l.entries.data());
        late_.push(l);
    }
    // Sends what was held back until now. Returns when the next one is due, 0 = none.
    raft::Time send_late(raft::Time now) {
        while (LE_UNLIKELY(!late_.empty())) {
            const Late& l = late_.top();
            if (l.due > now) return l.due;
            put(l.m, l.entries.data());
            late_.pop();
        }
        return 0;
    }

    // Everything that has arrived, up to a limit: on_message(message, entries).
    template <class F>
    LE_INLINE bool receive(F&& on_message) {
        bool any = false;
        for (int i = 0; i < 256; ++i) {
            struct {
                raft::Message m;
                std::array<raft::Entry, kMaxEntries> entries;
            } p;
            sockaddr_in from{};
            socklen_t from_len = sizeof from;
            const ssize_t n = ::recvfrom(socket_.get(), &p, sizeof p, MSG_TRUNC,
                                         reinterpret_cast<sockaddr*>(&from), &from_len);
            if (n < 0) break;
            any = true;
            // Right length, and from the machine it says it is from. This finds mistakes
            // in the settings. It does not stop an attacker, see docs/SECURITY.md.
            if (LE_UNLIKELY(static_cast<std::size_t>(n) < sizeof p.m || p.m.count > kMaxEntries ||
                            static_cast<std::size_t>(n) != sizeof p.m + p.m.count * sizeof(raft::Entry) ||
                            p.m.from >= address_.size() || p.m.from == self_ ||
                            from.sin_port != address_[p.m.from].sin_port ||
                            from.sin_addr.s_addr != address_[p.m.from].sin_addr.s_addr)) {
                ++stats_.refused;
                continue;
            }
            if (LE_UNLIKELY(trouble_.no_entries != nullptr) && p.m.count != 0 &&
                trouble_.no_entries->load(std::memory_order_relaxed))
                continue;
            ++stats_.received;
            on_message(p.m, p.entries.data());
        }
        return any;
    }

private:
    struct Late {
        raft::Time due;
        std::uint64_t order;
        raft::Message m;
        std::array<raft::Entry, kMaxEntries> entries;
        bool operator<(const Late& o) const { return due != o.due ? due > o.due : order > o.order; }
    };
    double unit() { return static_cast<double>(rng_() >> 11) * 0x1.0p-53; }
    LE_INLINE void put(const raft::Message& m, const raft::Entry* entries) noexcept {
        iovec parts[2] = {{const_cast<raft::Message*>(&m), sizeof m},
                          {const_cast<raft::Entry*>(entries), m.count * sizeof(raft::Entry)}};
        msghdr h{};
        h.msg_name = &address_[m.to];
        h.msg_namelen = sizeof(sockaddr_in);
        h.msg_iov = parts;
        h.msg_iovlen = m.count != 0 ? 2 : 1;
        (void)::sendmsg(socket_.get(), &h, MSG_NOSIGNAL);  // lost? Raft sends it again
    }

    const raft::NodeId self_;
    const PeerTrouble trouble_;
    const bool slow_;
    std::mt19937_64 rng_;
    std::vector<sockaddr_in> address_;
    net::Fd socket_;
    std::priority_queue<Late> late_;
    std::uint64_t order_ = 0;
    Stats stats_;
};

}  // namespace le::cluster

#pragma once
// Snapshot service: gives late joiners all resting orders at once, so they do
// not need every message since the morning.
//
// A separate program, so that the exchange does no extra work. It is an ordinary
// listener of the feed that keeps a book. A client connects by TCP, sends
// nothing, and receives one snapshot, then the connection closes:
//
//   magic[8] | session[10] | next u64 | messages u64 | bytes u64    (big-endian)
//   then `messages` times: length u16 | ITCH message
//
// The orders are 'A' messages, best queue place first, so applying them in this
// order gives the same queues. The snapshot contains the effect of every message
// before number `next`: go on with that one from the live feed.
#include <algorithm>
#include <map>
#include <memory>
#include <vector>

#include "le/book/market_book.hpp"
#include "le/common/clock.hpp"
#include "le/exchange/itch_encode.hpp"
#include "le/net/mold_udp.hpp"
#include "le/net/socket.hpp"

namespace le {

inline constexpr char kSnapshotMagic[8] = {'L', 'E', 'S', 'N', 'A', 'P', '1', '\n'};
inline constexpr std::size_t kSnapshotHeader = 42;

struct SnapshotInfo {
    net::MoldSession session{};
    std::uint64_t next = 0, messages = 0, bytes = 0;
};
// False if this is not the start of a snapshot. Needs kSnapshotHeader bytes.
inline bool read_snapshot_header(const std::uint8_t* p, SnapshotInfo& h) noexcept {
    std::memcpy(h.session.data(), p + 8, 10);
    h.next = itch::load_be<std::uint64_t>(p + 18);
    h.messages = itch::load_be<std::uint64_t>(p + 26);
    h.bytes = itch::load_be<std::uint64_t>(p + 34);
    return std::memcmp(p, kSnapshotMagic, 8) == 0 && h.next != 0;
}

struct SnapshotConfig {
    net::Endpoint feed_a{"239.192.0.1", 31001};
    net::Endpoint feed_b{"239.192.0.2", 31002};
    net::Endpoint retransmit{"127.0.0.1", 31003};
    net::Endpoint tcp{"127.0.0.1", 0};
    std::string interface_ip = "127.0.0.1";
    std::uint32_t max_orders = 1U << 20;
    std::uint64_t retransmit_timeout_ns = 5'000'000;
    // Everybody who arrives in between shares the next snapshot. So a flood of
    // connections costs us at most this many snapshots, not one for each.
    std::uint64_t min_interval_ns = 100'000'000;
    std::uint64_t client_timeout_ns = 10'000'000'000;  // finished by then, or cut off
    std::uint64_t session_timeout_ns = 1'000'000'000;  // then believe in a new exchange run
};

class SnapshotServer {
public:
    static constexpr std::size_t kMaxClients = 16;
    struct Stats {
        std::uint64_t clients = 0, refused = 0, served = 0, cut_off = 0;
        std::uint64_t snapshots = 0, restarts = 0;
    };

    explicit SnapshotServer(const SnapshotConfig& cfg)
        : cfg_(cfg),
          feed_a_(net::udp_receiver(cfg.feed_a, cfg.interface_ip)),
          feed_b_(net::udp_receiver(cfg.feed_b, cfg.interface_ip)),
          retransmit_(net::udp_sender(cfg.retransmit)),
          listener_(net::tcp_listen(cfg.tcp)),
          copy_(std::make_unique<Copy>(cfg.max_orders)) {
        net::hint_option(retransmit_, SOL_SOCKET, SO_RCVBUF, 8 << 20);
        net::hint_option(retransmit_, SOL_SOCKET, SO_RCVBUFFORCE, 8 << 20);
    }

    // One turn. Returns true if there was anything to do.
    bool poll() {
        bool busy = false;
        for (int i = 0; i < 64; ++i) {
            const bool a = receive(feed_a_), b = receive(feed_b_);
            if (!a && !b) break;
            busy = true;
        }
        if (LE_UNLIKELY(copy_->rx.in_gap())) recover();
        accept_clients();
        make_snapshot();
        for (Client& c : clients_) busy |= serve(c);
        return busy;
    }

    std::uint16_t tcp_port() const { return net::local_port(listener_); }
    std::uint16_t feed_a_port() const { return net::local_port(feed_a_); }
    std::uint64_t expected() const noexcept { return copy_->rx.expected(); }
    const Stats& stats() const noexcept { return stats_; }
    // Does our copy match the exchange, as far as we can know?
    bool ready() const noexcept {
        return copy_->rx.expected() > 1 && !copy_->rx.in_gap() && !broken();
    }
    // The stream has no holes, so a book error is for good (book too small).
    bool broken() const noexcept {
        const auto& s = copy_->book.stats();
        return (s.capacity_drops | s.unknown_order | s.inconsistent) != 0;
    }

private:
    using Bytes = std::vector<std::uint8_t>;
    struct Copy {  // everything about one run of the exchange
        explicit Copy(std::uint32_t max_orders) : book(max_orders) {}
        net::MoldReceiver rx;
        MarketBook book;
        // Messages about a whole stock: the directory 'R' and the trading state
        // 'H'. Only the newest of each kind counts.
        std::map<std::pair<std::uint8_t, SymbolId>, Bytes> about_stocks;
    };
    struct Client {
        net::Fd fd;
        std::shared_ptr<const Bytes> snapshot;  // null = still waiting for one
        std::size_t sent = 0;
        std::uint64_t arrived = 0;
    };

    bool receive(const net::Fd& fd) {
        std::uint8_t buf[2048];
        const std::size_t n = net::udp_recv(fd, buf, sizeof buf);
        if (n == 0) return false;
        const auto st = copy_->rx.on_packet(buf, n, [this](const std::uint8_t* m, std::size_t len) {
            if (copy_->book.apply(m, len) != itch::ParseResult::Ok) return;
            if (LE_UNLIKELY(m[0] == 'R' || m[0] == 'H'))
                copy_->about_stocks[{m[0], itch::load_be<std::uint16_t>(m + 1)}].assign(m, m + len);
        });
        if (st == net::MoldStatus::WrongSession) {
            // The exchange was restarted: once its old session is quiet, start over.
            if (mono_ns() - last_good_ > cfg_.session_timeout_ns) {
                copy_ = std::make_unique<Copy>(cfg_.max_orders);
                last_good_ = mono_ns();
                ++stats_.restarts;
            }
        } else if (st != net::MoldStatus::Malformed) {
            last_good_ = mono_ns();
        }
        return true;
    }
    void recover() {
        std::uint8_t request[net::kMoldHeader];
        while (copy_->rx.make_request(request, mono_ns(), cfg_.retransmit_timeout_ns))
            net::udp_send(retransmit_, request, sizeof request);
        while (receive(retransmit_)) {}
    }

    void accept_clients() {
        for (;;) {
            net::Fd fd(::accept4(listener_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (!fd) return;
            ++stats_.clients;
            const auto free = std::find_if(std::begin(clients_), std::end(clients_),
                                           [](const Client& c) { return !c.fd; });
            if (free == std::end(clients_) || broken()) {
                ++stats_.refused;  // fd closes itself, and the client looks for another way
                continue;
            }
            net::hint_option(fd, SOL_SOCKET, SO_SNDBUF, 128 << 10);  // less kernel memory for each, too
            *free = Client{std::move(fd), nullptr, 0, mono_ns()};
        }
    }

    // For everybody who is waiting. It must be made AFTER they arrived: they began
    // to collect the live feed before that, so the two are sure to fit together.
    void make_snapshot() {
        const bool wanted = std::any_of(std::begin(clients_), std::end(clients_),
                                        [](const Client& c) { return c.fd && !c.snapshot; });
        const std::uint64_t now = mono_ns();
        if (!wanted || !ready() || now - last_snapshot_ < cfg_.min_interval_ns) return;
        last_snapshot_ = now;
        ++stats_.snapshots;
        auto out = std::make_shared<Bytes>(kSnapshotHeader);
        std::uint64_t messages = 0;
        const auto add = [&](const std::uint8_t* m, std::size_t len) {
            ++messages;
            out->push_back(static_cast<std::uint8_t>(len >> 8));
            out->push_back(static_cast<std::uint8_t>(len));
            out->insert(out->end(), m, m + len);
        };
        std::uint8_t m[itch::kMaxMessage];
        for (const auto& [key, msg] : copy_->about_stocks) add(msg.data(), msg.size());
        for (std::uint32_t s = 0; s < 65536; ++s) {
            const auto locate = static_cast<SymbolId>(s);
            const Book* book = copy_->book.book(locate);
            if (book == nullptr) continue;
            const auto name = copy_->about_stocks.find({std::uint8_t{'R'}, locate});
            const char* stock = name == copy_->about_stocks.end()
                                    ? "        "
                                    : reinterpret_cast<const char*>(name->second.data() + 11);
            for (const Side side : {Side::Buy, Side::Sell})
                book->side(side).for_each([&](std::int32_t key, const Level& l) {
                    const OrderPool& pool = copy_->book.pool();
                    for (OrderIdx i = l.head; i != kNil; i = pool[i].next)
                        add(m, itch::encode_add(m, locate, pool[i].id, side, pool[i].qty, stock,
                                                key_to_price(side, key), 0));
                    return true;
                });
        }
        std::uint8_t* h = out->data();
        std::memcpy(h, kSnapshotMagic, 8);
        std::memcpy(h + 8, copy_->rx.session().data(), 10);
        itch::store_be<std::uint64_t>(h + 18, copy_->rx.expected());
        itch::store_be<std::uint64_t>(h + 26, messages);
        itch::store_be<std::uint64_t>(h + 34, out->size() - kSnapshotHeader);
        for (Client& c : clients_)
            if (c.fd && !c.snapshot) c.snapshot = out;
    }

    // Never waits: what the kernel does not take now goes out in a later turn. The
    // time limit frees the place and the memory of a client that does not read.
    // Whatever a client sends stays unread in the kernel, which limits it.
    bool serve(Client& c) {
        if (!c.fd) return false;
        if (mono_ns() - c.arrived > cfg_.client_timeout_ns) {
            ++stats_.cut_off;
            c = Client{};
            return true;
        }
        if (!c.snapshot) return false;
        const std::size_t part = std::min<std::size_t>(c.snapshot->size() - c.sent, 256 << 10);
        const ssize_t n = ::send(c.fd.get(), c.snapshot->data() + c.sent, part, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR) return false;
            ++stats_.cut_off;
            c = Client{};
            return true;
        }
        c.sent += static_cast<std::size_t>(n);
        if (c.sent == c.snapshot->size()) {
            ++stats_.served;
            c = Client{};
        }
        return true;
    }

    SnapshotConfig cfg_;
    net::Fd feed_a_, feed_b_, retransmit_, listener_;
    std::unique_ptr<Copy> copy_;
    Client clients_[kMaxClients];
    std::uint64_t last_good_ = 0, last_snapshot_ = 0;
    Stats stats_;
};

// The other end. Collects the whole snapshot first and hands it out only when it
// is complete: half a snapshot in a book would be worse than none.
class SnapshotClient {
public:
    enum class Status : std::uint8_t { Working, Complete, Failed };

    // Throws if nobody answers. `max_orders` limits the memory a wrong server can cost us.
    SnapshotClient(const net::Endpoint& server, std::uint32_t max_orders)
        : fd_(net::tcp_connect(server)),
          max_bytes_(kSnapshotHeader + (std::size_t{max_orders} + 2 * 65536) * (itch::kMaxMessage + 2)) {}

    Status poll() {
        while (status_ == Status::Working) {
            std::uint8_t part[1 << 16];
            const ssize_t n = ::recv(fd_.get(), part, sizeof part, 0);
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) break;
            if (n > 0) data_.insert(data_.end(), part, part + n);
            if (n > 0 && data_.size() <= max_bytes_) continue;
            // The server closes when it is done, so now it must all be there.
            status_ = n == 0 && valid() ? Status::Complete : Status::Failed;
        }
        return status_;
    }
    const SnapshotInfo& info() const noexcept { return info_; }
    template <class F>
    void for_each(F&& f) const {  // Complete only
        for (std::size_t at = kSnapshotHeader; at < data_.size();) {
            const std::size_t len = itch::load_be<std::uint16_t>(data_.data() + at);
            f(data_.data() + at + 2, len);
            at += 2 + len;
        }
    }

private:
    bool valid() {
        if (data_.size() < kSnapshotHeader || !read_snapshot_header(data_.data(), info_)) return false;
        if (info_.bytes != data_.size() - kSnapshotHeader) return false;
        std::uint64_t n = 0;
        std::size_t at = kSnapshotHeader;
        for (; data_.size() - at >= 2; ++n) {
            const std::size_t len = itch::load_be<std::uint16_t>(data_.data() + at);
            if (data_.size() - at - 2 < len) return false;
            at += 2 + len;
        }
        return at == data_.size() && n == info_.messages;
    }
    net::Fd fd_;
    std::size_t max_bytes_;
    std::vector<std::uint8_t> data_;
    SnapshotInfo info_;
    Status status_ = Status::Working;
};

}  // namespace le

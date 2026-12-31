#pragma once
// The trading process. One hot thread does everything from packet to order
// ("run to completion"): receive -> book -> strategy -> risk -> send. Handing the
// work to a second thread would cost more (~100 ns per hop) than the work itself.
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "le/book/market_book.hpp"
#include "le/common/clock.hpp"
#include "le/common/histogram.hpp"
#include "le/exchange/itch_encode.hpp"
#include "le/exchange/snapshot.hpp"
#include "le/net/gap_requests.hpp"
#include "le/net/mold_udp.hpp"
#include "le/net/order_entry.hpp"
#include "le/net/socket.hpp"
#include "le/net/xdp_receiver.hpp"
#include "le/trading/risk.hpp"
#include "le/trading/strategy.hpp"

namespace le {

struct TraderConfig {
    net::Endpoint feed_a{"239.192.0.1", 31001};
    net::Endpoint feed_b{"239.192.0.2", 31002};
    std::string interface_ip = "127.0.0.1";
    // Not empty: receive the feeds from this card through AF_XDP (needs root).
    std::string xdp_interface;
    net::Credentials login{.account = 1};
    std::string symbol = "AAPL";
    std::uint32_t max_orders = 1U << 20;  // resting orders over ALL symbols on the feed
    MakerParams maker;
    RiskLimits risk;
    std::uint64_t stale_ns = 1'000'000'000;           // feed silent this long: pull quotes
    std::uint64_t retransmit_timeout_ns = 5'000'000;  // ask again after this
    // Where to get the books when joining late. None = by retransmission.
    std::optional<net::Endpoint> snapshot;
    std::uint64_t snapshot_timeout_ns = 5'000'000'000;  // then retransmission after all
};

// `Client` is the order connection: net::OrderClient, or cluster::ClusterClient, which
// finds the new leader by itself when an exchange machine dies.
template <class Client>
class BasicTrader {
public:
    struct Stats {
        std::uint64_t packets = 0, duplicates = 0, gaps = 0, retransmit_requests = 0;
        std::uint64_t bad_packets = 0, bad_messages = 0;
        std::uint64_t news = 0, replaces = 0, cancels = 0;
        std::uint64_t fills = 0, shares = 0, rejects = 0;
        std::uint64_t risk[kRiskResults] = {};
        std::uint64_t snapshot_messages = 0;  // 0 = joined without a snapshot
    };

    // Opens the feeds first. Messages sent before connect() are then waiting in
    // the socket, and anything older is repaired as a gap.
    explicit BasicTrader(const TraderConfig& cfg)
        : cfg_(cfg),
          stock_(pad_ticker(cfg.symbol)),
          book_(cfg.max_orders),
          risk_(cfg.risk, 1e9 / ns_per_tick()),
          stale_ticks_(to_ticks(cfg.stale_ns)),
          retransmit_ticks_(to_ticks(cfg.retransmit_timeout_ns)),
          joining_(cfg.snapshot.has_value()) {
        if (cfg.xdp_interface.empty()) {
            feed_a_ = net::udp_receiver(cfg.feed_a, cfg.interface_ip);
            feed_b_ = net::udp_receiver(cfg.feed_b, cfg.interface_ip);
        } else {  // one receiver for both feeds: a card has room for one filter
            xdp_ = std::make_unique<net::XdpReceiver>(net::XdpConfig{.interface = cfg.xdp_interface},
                                                      std::vector{cfg.feed_a, cfg.feed_b});
        }
        if (joining_) rx_.hold();  // collect the live feed until the snapshot is here
    }

    void connect(const typename Client::Address& orders, const net::Endpoint& retransmit) {
        connect(orders, std::vector{retransmit});
    }
    // Several addresses: if one does not answer, the next one is asked.
    void connect(const typename Client::Address& orders, const std::vector<net::Endpoint>& retransmit) {
        orders_ = Client(orders, cfg_.login);
        retransmit_ = net::GapRequests(retransmit);
        was_connected_ = true;
        if (!joining_) return;
        join_until_ = mono_ns() + cfg_.snapshot_timeout_ns;
        try {
            snapshot_.emplace(*cfg_.snapshot, cfg_.max_orders);
        } catch (const std::system_error&) {}  // no such service: join() falls back
    }

    // One turn of the hot loop. Returns true if there was anything to do.
    bool poll() {
        // Empty the feed before reading replies. A reply handled ahead of older
        // feed packets would show our orders at places the book does not know yet.
        bool busy = false;
        if (LE_UNLIKELY(xdp_ != nullptr)) {
            busy = xdp_->poll([this](const std::uint8_t* p, std::size_t n) {
                on_packet(p, n, ticks());
            }) != 0;
        } else for (int i = 0; i < 64; ++i) {  // bounded: a busy feed must not block the rest
            const bool a = receive(feed_a_), b = receive(feed_b_);
            if (!a && !b) break;
            busy = true;
        }
        if (LE_UNLIKELY(joining_)) join();
        if (LE_UNLIKELY(rx_.in_gap())) recover();
        busy |= orders_.poll([this](const net::ExecReport& r) { on_report(r); });
        if (LE_UNLIKELY(was_connected_ && !orders_.connected())) on_disconnect();
        // Prices we can no longer trust must not stay in the market.
        if (LE_UNLIKELY(quoting_allowed_ && ticks() - last_packet_ > stale_ticks_)) {
            quoting_allowed_ = false;
            requote(0);
        }
        return busy;
    }

    // Trips the kill switch and waits for the exchange to confirm the cancels.
    // True if nothing is left in the market.
    bool shutdown(std::uint64_t timeout_ns = 200'000'000) {
        risk_.kill();
        requote(0);
        const std::uint64_t end = mono_ns() + timeout_ns;
        while (!flat_quotes() && orders_.connected() && mono_ns() < end) poll();
        return flat_quotes();
    }

    bool connected() const noexcept { return orders_.connected(); }
    const Client& orders() const noexcept { return orders_; }
    bool session_over() const noexcept { return session_over_; }
    // Why the trader gave up on its book, or nullptr if it did not.
    const char* halt_reason() const noexcept { return halt_reason_; }
    const net::XdpReceiver* xdp() const noexcept { return xdp_.get(); }  // null = normal sockets
    // Only for normal sockets.
    std::uint16_t feed_a_port() const { return net::local_port(feed_a_); }
    std::uint16_t feed_b_port() const { return net::local_port(feed_b_); }
    const MarketBook& book() const noexcept { return book_; }
    const net::MoldReceiver& receiver() const noexcept { return rx_; }
    RiskGate& risk() noexcept { return risk_; }
    const Stats& stats() const noexcept { return stats_; }
    std::int64_t position() const noexcept { return risk_.position(); }
    std::int64_t cash() const noexcept { return cash_; }  // 1/10000 dollars
    // Value of cash plus position at the current mid price, 1/10000 dollars.
    std::int64_t pnl() const noexcept { return cash_ + position() * last_mid_; }
    bool flat_quotes() const noexcept {
        return bid_.state == State::Idle && ask_.state == State::Idle;
    }
    const Histogram& packet_to_decision() const noexcept { return to_decision_; }
    const Histogram& packet_to_sent() const noexcept { return to_sent_; }
    const Histogram& gap_time() const noexcept { return gap_time_; }  // how long each gap lasted

private:
    // At most ONE request per quote is under way at any time. While we wait we
    // only remember the newest wish (want_) and act on it when the answer comes.
    enum class State : std::uint8_t { Idle, PendingNew, Live, PendingReplace, PendingCancel };
    struct Slot {
        Side side;
        State state = State::Idle;
        OrderId id = 0;            // 0 until accepted
        std::uint64_t token = 0;   // of the request under way
        Price price = 0;
        Qty leaves = 0;            // still open at `price`; 0 = order is gone
        Price next_price = 0;      // PendingNew/PendingReplace: what was asked for
        Qty next_qty = 0;
    };

    static std::uint64_t to_ticks(std::uint64_t ns) {
        return static_cast<std::uint64_t>(static_cast<double>(ns) / ns_per_tick());
    }

    // ---------------- market data ----------------

    // Three callers and a big body: one shared copy keeps the instruction cache
    // small, and a call costs only about a nanosecond. Same for requote().
    LE_NOINLINE bool receive(const net::Fd& fd) {
        std::uint8_t buf[2048];
        const std::size_t n = net::udp_recv(fd, buf, sizeof buf);
        if (n == 0) return false;
        on_packet(buf, n, ticks());  // the clock starts when the kernel hands us the packet
        return true;
    }

    void on_packet(const std::uint8_t* p, std::size_t n, std::uint64_t received) {
        ++stats_.packets;
        const bool was_gap = rx_.in_gap();
        const net::MoldStatus st = rx_.on_packet(p, n, [this](const std::uint8_t* m, std::size_t len) {
            on_message(m, len);
        });
        if (LE_UNLIKELY(st == net::MoldStatus::Malformed || st == net::MoldStatus::WrongSession)) {
            ++stats_.bad_packets;
            return;
        }
        last_packet_ = received;
        check_book();
        if (st == net::MoldStatus::Duplicate) ++stats_.duplicates;
        if (LE_UNLIKELY(st == net::MoldStatus::EndOfSession)) session_over_ = true;
        if (LE_UNLIKELY(was_gap != rx_.in_gap())) {
            if (was_gap) {
                gap_time_.record(ticks() - gap_since_);
            } else {
                ++stats_.gaps;
                gap_since_ = received;
            }
        }
        // During a gap the book is missing something, so its prices may be wrong.
        const bool ok = !rx_.in_gap() && !session_over_;
        if (st == net::MoldStatus::Duplicate && ok == quoting_allowed_) return;
        quoting_allowed_ = ok;
        requote(received);
    }

    LE_INLINE void on_message(const std::uint8_t* m, std::size_t len) {
        // Our stock's number is announced once, in the directory.
        if (LE_UNLIKELY(len == 39 && m[0] == 'R' && std::memcmp(m + 11, stock_.data(), 8) == 0))
            locate_ = itch::load_be<std::uint16_t>(m + 1);
        if (LE_UNLIKELY(book_.apply(m, len) != itch::ParseResult::Ok)) ++stats_.bad_messages;
    }

    // Late start: load the snapshot, then go on with the live messages that were
    // collected meanwhile. If there is no usable snapshot, start at number 1 and
    // let the retransmission server fill in the past.
    LE_COLD void join() {
        if (!was_connected_) return;  // connect() was not called yet
        const auto st = snapshot_ ? snapshot_->poll() : SnapshotClient::Status::Failed;
        const bool failed = st == SnapshotClient::Status::Failed || mono_ns() > join_until_;
        if (!failed && (st == SnapshotClient::Status::Working || !rx_.have_session())) return;
        const auto deliver = [this](const std::uint8_t* m, std::size_t len) { on_message(m, len); };
        joining_ = false;
        // Another session name: the service still shows an earlier run of the exchange.
        if (failed || snapshot_->info().session != rx_.session()) {
            rx_.join(1, deliver);
        } else {
            stats_.snapshot_messages = snapshot_->info().messages;
            snapshot_->for_each(deliver);
            rx_.join(snapshot_->info().next, deliver);
        }
        snapshot_.reset();
    }

    // The stream has no holes, so a book error means our picture is wrong for good
    // (for example, too little room for all orders). Nothing repairs that.
    LE_INLINE void check_book() noexcept {
        const auto& b = book_.stats();
        if (LE_LIKELY((b.capacity_drops | b.unknown_order | b.inconsistent) == 0)) return;
        if (halt_reason_) return;
        halt_reason_ = b.capacity_drops  ? "order book is full, raise --max-orders"
                       : b.unknown_order ? "feed refers to an unknown order"
                                         : "feed contradicts the order book";
        risk_.kill();
    }

    LE_COLD void recover() {
        if (!retransmit_) return;
        stats_.retransmit_requests += retransmit_.ask(rx_, ticks(), retransmit_ticks_);
        for (const net::Fd& fd : retransmit_.sockets())
            while (receive(fd)) {}
    }

    // Best prices WITHOUT our own orders. Otherwise we would chase ourselves:
    // our bid raises the fair price, which raises our bid, and so on.
    LE_INLINE Bbo others_bbo() const {
        Bbo b;
        const Book* book = locate_ ? book_.book(locate_) : nullptr;
        if (LE_UNLIKELY(book == nullptr)) return b;
        const auto best = [&](const Slot& own, Price& price, std::uint64_t& qty) {
            book->side(own.side).for_each([&](std::int32_t key, const Level& l) {
                price = key_to_price(own.side, key);
                const std::uint64_t mine = own_qty_at(own, price);
                qty = l.qty > mine ? l.qty - mine : 0;
                return qty == 0;  // only our own order here: look one level deeper
            });
        };
        best(bid_, b.bid, b.bid_qty);
        best(ask_, b.ask, b.ask_qty);
        return b;
    }
    // The feed and the order replies travel separately, so either can be a little
    // ahead. Counting the requested price too makes that mostly invisible; what
    // remains is a wrong guess for a few microseconds, corrected by the next packet.
    static LE_INLINE std::uint64_t own_qty_at(const Slot& s, Price price) noexcept {
        if (s.state == State::Idle) return 0;
        if (s.leaves != 0 && s.price == price) return s.leaves;
        const bool asked = s.state == State::PendingNew || s.state == State::PendingReplace;
        return asked && s.next_price == price ? s.next_qty : 0;
    }

    // ---------------- decision ----------------

    // `received` = arrival time of the packet that caused this, 0 = not a packet.
    LE_NOINLINE void requote(std::uint64_t received) {
        want_ = Quotes{};
        // During an auction the book may be crossed and nothing trades until the
        // end, so its prices say little. Stay out.
        if (LE_LIKELY(quoting_allowed_ && !risk_.killed() && book_.trading(locate_))) {
            const Bbo b = others_bbo();
            if (b.two_sided() && b.bid < b.ask) {
                const Price mid = b.bid + (b.ask - b.bid) / 2;
                last_mid_ = mid;
                // Collar reference: a slow average, so that one crazy book update
                // cannot move the reference together with the quote it should stop.
                reference_ = reference_ == 0 ? mid : reference_ + (mid - reference_) / 16;
                want_ = make_quotes(b, position(), cfg_.maker);
            }
        }
        // Moving up: ask first. Moving down: bid first. Else our two quotes could
        // meet each other at the exchange.
        if (want_.ask_qty != 0 && ask_.leaves != 0 && want_.ask > ask_.price) {
            reconcile(ask_, bid_, want_.ask, want_.ask_qty, received);
            reconcile(bid_, ask_, want_.bid, want_.bid_qty, received);
        } else {
            reconcile(bid_, ask_, want_.bid, want_.bid_qty, received);
            reconcile(ask_, bid_, want_.ask, want_.ask_qty, received);
        }
    }

    // Take one step from what is in the market towards what we want there.
    void reconcile(Slot& s, const Slot& other, Price price, Qty qty,
                             std::uint64_t received) {
        if (s.state != State::Idle && s.state != State::Live) return;  // wait for the answer
        if (LE_UNLIKELY(!orders_.ready())) return;
        if (s.state == State::Idle) {
            if (qty == 0 || meets(s.side, price, other)) return;
            if (!approved(s, qty, price)) return;
            const std::uint64_t decided = ticks();
            s.state = State::PendingNew;
            s.token = ++last_token_;
            s.next_price = price;
            s.next_qty = qty;
            // Post-only: the exchange rejects it if it would trade at once, for
            // example because our view of the book is a moment old.
            orders_.send_new(s.token, static_cast<SymbolId>(locate_ - 1), s.side, OrdType::PostOnly,
                             qty, price);
            ++stats_.news;
            return record(received, decided);
        }
        // Topping up after a small fill would cost our place in the queue, so
        // wait until less than half is left.
        const bool keep = qty != 0 && price == s.price && s.leaves <= qty && s.leaves * 2 >= qty;
        if (keep) return;
        // If the new price is refused, the old one is still wrong: take it out.
        if (qty == 0 || meets(s.side, price, other) || !approved(s, qty, price))
            return cancel(s, received);
        const std::uint64_t decided = ticks();
        s.state = State::PendingReplace;
        s.token = ++last_token_;
        s.next_price = price;
        s.next_qty = qty;
        orders_.send_replace(s.token, s.id, qty, price);
        ++stats_.replaces;
        record(received, decided);
    }
    void cancel(Slot& s, std::uint64_t received) {
        const std::uint64_t decided = ticks();
        risk_.on_cancel_sent(decided);
        s.state = State::PendingCancel;
        s.token = ++last_token_;
        orders_.send_cancel(s.token, s.id);
        ++stats_.cancels;
        record(received, decided);
    }
    LE_INLINE bool approved(const Slot& s, Qty qty, Price price) noexcept {
        const RiskResult r = risk_.approve(s.side, qty, price, reference_, ticks());
        ++stats_.risk[static_cast<std::size_t>(r)];
        return r == RiskResult::Ok;
    }
    // Would `price` trade against our own order on the other side? Orders travel
    // in sequence on one connection, so what counts is what we asked for last.
    static LE_INLINE bool meets(Side side, Price price, const Slot& other) noexcept {
        if (other.state == State::Idle) return false;
        const bool asked = other.state == State::PendingNew || other.state == State::PendingReplace;
        const Price p = asked ? other.next_price : other.price;
        return side == Side::Buy ? price >= p : price <= p;
    }
    LE_INLINE void record(std::uint64_t received, std::uint64_t decided) noexcept {
        if (received == 0) return;
        // Only the first order after a packet. A second one waited for the first
        // send, so its time would say nothing about how fast we decide.
        if (received == timed_packet_) return;
        timed_packet_ = received;
        to_decision_.record(decided - received);
        to_sent_.record(ticks() - received);
    }

    // ---------------- replies ----------------

    // Replies arrive in the order the engine produced them. The interesting case
    // is a fill that happens while our replace or cancel is on its way: we then
    // get the Fill first, and the Rejected ("unknown order") after it.
    //
    // A report about an order that is in neither slot: one that an earlier run
    // of this trader left in the book. It is cancelled at login, but may trade
    // before that, so it counts for position and risk.
    void on_report(const net::ExecReport& r) {
        Slot& s = r.side == Side::Buy ? bid_ : ask_;
        switch (r.kind) {
            case net::ExecKind::Accepted:
                if (s.state != State::PendingNew || r.token != s.token) return;
                s.state = State::Live;
                s.id = r.order_id;
                s.price = r.price;
                s.leaves = r.leaves;
                break;
            case net::ExecKind::Fill:
                // The position is right even if we no longer know the order.
                ++stats_.fills;
                stats_.shares += r.last_qty;
                cash_ += (r.side == Side::Buy ? -1 : 1) * static_cast<std::int64_t>(r.price) *
                         static_cast<std::int64_t>(r.last_qty);
                risk_.on_fill(r.side, r.last_qty);
                if (r.order_id != s.id) return;
                s.leaves = r.leaves;
                // With a request under way, stay in that state: its Rejected is coming.
                if (s.leaves == 0 && s.state == State::Live) s.state = State::Idle;
                break;
            case net::ExecKind::Replaced:
                if (r.order_id != s.id) return;
                risk_.release(s.side, s.leaves);  // the old order's shares
                s.state = State::Live;
                s.id = r.new_order_id;
                s.price = r.price;
                s.leaves = r.leaves;
                break;
            case net::ExecKind::Canceled:
                risk_.release(r.side, r.last_qty);
                if (r.order_id != s.id) return;
                s.leaves = 0;
                s.state = State::Idle;
                break;
            case net::ExecKind::OrderStatus:
                risk_.adopt(r.side, r.leaves);
                risk_.on_cancel_sent(ticks());
                orders_.send_cancel(0, r.order_id);
                return;
            case net::ExecKind::EndOfStatus: break;  // now we may quote
            case net::ExecKind::Rejected: return on_reject(r);
            case net::ExecKind::AuctionStarted:
            case net::ExecKind::Uncrossed: return;  // only the operator gets these
        }
        requote(0);
    }
    // A rejected cancel or replace does not tell us the side, so match by token.
    void on_reject(const net::ExecReport& r) {
        // Token 0: a cancel of an old order, which had just filled.
        Slot* s = r.token == 0            ? nullptr
                  : r.token == bid_.token ? &bid_
                  : r.token == ask_.token ? &ask_
                                          : nullptr;
        if (s == nullptr || s->state == State::Idle || s->state == State::Live) return;
        ++stats_.rejects;
        if (s->state == State::PendingNew || s->state == State::PendingReplace)
            risk_.release(s->side, s->next_qty);
        // Does the old order still exist? A fill with leaves 0 has told us if not.
        s->state = s->state != State::PendingNew && s->leaves != 0 ? State::Live : State::Idle;
        // No requote here: the same book would give the same price and the same
        // reject, in an endless loop. The next packet brings new information.
    }

    // The exchange cancels our orders when the connection drops, but fills in the
    // last moments may be lost, so our position is no longer certain. Stop for good.
    LE_COLD void on_disconnect() {
        was_connected_ = false;
        risk_.kill();
        for (Slot* s : {&bid_, &ask_}) {
            s->state = State::Idle;
            s->leaves = 0;
        }
    }

    TraderConfig cfg_;
    Stock8 stock_;
    net::Fd feed_a_, feed_b_;
    net::GapRequests retransmit_;
    std::unique_ptr<net::XdpReceiver> xdp_;  // if set, feed_a_ and feed_b_ are not open
    net::MoldReceiver rx_;
    MarketBook book_;
    SymbolId locate_ = 0;  // 0 until the directory message arrives
    bool quoting_allowed_ = false, session_over_ = false, was_connected_ = false;
    std::uint64_t last_packet_ = 0;
    const char* halt_reason_ = nullptr;

    Quotes want_;
    Slot bid_{.side = Side::Buy}, ask_{.side = Side::Sell};
    Price reference_ = 0, last_mid_ = 0;
    std::uint64_t last_token_ = 0;
    Client orders_;
    RiskGate risk_;
    std::int64_t cash_ = 0;
    std::uint64_t stale_ticks_, retransmit_ticks_;
    bool joining_;  // waiting for a snapshot
    std::uint64_t join_until_ = 0;
    std::optional<SnapshotClient> snapshot_;
    Stats stats_;
    std::uint64_t gap_since_ = 0;
    std::uint64_t timed_packet_ = 0;  // arrival time of the last packet we measured
    Histogram to_decision_, to_sent_, gap_time_;
};
using Trader = BasicTrader<net::OrderClient>;

}  // namespace le

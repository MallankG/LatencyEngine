#pragma once
// A whole market in one thread and in simulated time, for the browser demo.
//
// Real code: matching engine, ITCH messages, MoldUDP64 framing and repair, order
// book, strategy, risk checks. Simulated: the network (it delays and loses
// packets), the clock, the traders, and the journal, which is kept in memory.
//
// Everything is decided by the seed and the calls, so a run can be repeated
// exactly. test_demo.cpp and the browser test compare the same hash.
#include <deque>
#include <memory>
#include <vector>

#include "le/demo/crowd.hpp"
#include "le/demo/feed_view.hpp"
#include "le/demo/maker.hpp"
#include "le/exchange/itch_encode.hpp"
#include "le/match/matching_engine.hpp"
#include "le/net/mold_udp.hpp"

namespace le::demo {

class Simulator {
public:
    static constexpr OwnerId kUser = 1;
    static constexpr SymbolId kLocate = 1;
    static constexpr std::uint32_t kMaxOrders = 16'384;
    static constexpr std::size_t kMaxJournal = 1'000'000;
    static constexpr std::uint64_t kOrderDelay = 2 * kMs;  // one way, client <-> exchange
    static constexpr std::uint64_t kFeedDelay = 1 * kMs;   // feed A; B is a little slower
    static constexpr std::uint64_t kAskAgain = 40 * kMs;   // a retransmission got lost
    static constexpr std::uint64_t kHeartbeat = 100 * kMs;
    static constexpr std::uint64_t kSilence = 300 * kMs;  // then the trader pulls its quotes

    struct UserOrder {
        OrderId id;
        Side side;
        Price price;
        Qty left, shown;  // left includes hidden shares
    };
    struct Note {  // something that happened to the visitor's orders
        std::uint64_t no;
        Event event;
    };
    struct FeedStats {
        std::uint64_t sent[2] = {}, lost[2] = {};
        std::uint64_t duplicates = 0, gaps = 0, requests = 0, resent = 0;
        std::uint64_t last_repair_ns = 0;
    };
    struct Recovery {
        std::uint64_t commands = 0, before = 0, after = 0;
    };

    explicit Simulator(std::uint64_t seed)
        : names_{pad_ticker("DEMO")},
          crowd_(seed, 0, 1'000'000),
          net_rng_(seed ^ 0x9E3779B97F4A7C15ULL),
          view_(kMaxOrders, kSecond) {
        start_engine();
        for (std::size_t i = 0; i < 1'500; ++i) execute(crowd_.next(now_, false));
        next_order_ = now_;
    }

    void step(std::uint64_t ns) {
        const std::uint64_t end = now_ + ns;
        for (;;) {
            const std::uint64_t t = next_time();
            if (t > end) break;
            now_ = std::max(now_, t);
            run_due();
        }
        now_ = end;
    }

    // ---- what a visitor can do ----
    void user_order(Side side, OrdType type, Qty qty, Price price, Qty display) {
        Command c;
        c.owner = kUser;
        c.side = side;
        c.ord = type;
        c.qty = qty;
        c.price = price;
        c.display = display;
        send(c);
    }
    void user_cancel(OrderId id) {
        Command c;
        c.type = CmdType::Cancel;
        c.owner = kUser;
        c.order_id = id;
        send(c);
    }
    void user_replace(OrderId id, Qty qty, Price price) {
        Command c;
        c.type = CmdType::Replace;
        c.owner = kUser;
        c.order_id = id;
        c.qty = qty;
        c.price = price;
        send(c);
    }
    void auction(bool start) {
        Command c;
        c.type = start ? CmdType::StartAuction : CmdType::Uncross;
        c.owner = kOperator;
        send(c);
    }
    void set_loss(unsigned percent_a, unsigned percent_b) noexcept {
        loss_[0] = std::min(percent_a, 100U);
        loss_[1] = std::min(percent_b, 100U);
    }
    void cut_feeds(std::uint64_t ns) noexcept { cut_until_ = now_ + ns; }
    void set_maker(bool on) noexcept { maker_on_ = on; }
    void set_rate(unsigned per_second) noexcept { rate_ = std::clamp(per_second, 1U, 2'000U); }

    // Like `kill -9`: the engine and everything in its memory is gone. Only the
    // journal is left. Commands on their way there are lost, and their senders
    // notice, because the connection breaks.
    void crash() {
        if (!engine_) return;
        recovery_ = {journal_.size(), engine_->state_hash(), 0};
        engine_.reset();
        requests_.clear();
        history_.reset();
        std::deque<Late<Command>> lost;
        lost.swap(commands_);
        for (const auto& c : lost) refuse(c.item);
    }
    // A new engine runs the journal again. The same input gives the same state.
    void restart() {
        if (engine_) return;
        start_engine();
        for (const Command& c : journal_)
            engine_->process(c, [&](const Event& e) { publish(e, false); });
        recovery_.after = engine_->state_hash();
        // The feed goes on with the next number, so nobody has to start again.
        packetizer_->flush([](const std::uint8_t*, std::size_t) {});
        next_order_ = next_beat_ = now_;
    }

    // ---- what the screen shows ----
    std::uint64_t now() const noexcept { return now_; }
    bool down() const noexcept { return !engine_; }
    bool in_auction() const noexcept { return engine_ && engine_->in_auction(0); }
    bool full() const noexcept { return journal_.size() >= kMaxJournal; }
    const MatchingEngine* engine() const noexcept { return engine_.get(); }
    const FeedView& view() const noexcept { return view_; }
    const Maker& maker() const noexcept { return maker_; }
    bool maker_on() const noexcept { return maker_on_; }
    bool in_gap() const noexcept { return receiver_.in_gap(); }
    std::uint64_t published() const noexcept { return last_seq_; }
    std::uint64_t received() const noexcept { return receiver_.expected() - 1; }
    bool feed_silent() const noexcept { return now_ - heard_ > kSilence; }
    const FeedStats& feed() const noexcept { return stats_; }
    const Recovery& recovery() const noexcept { return recovery_; }
    std::size_t journaled() const noexcept { return journal_.size(); }
    const std::vector<UserOrder>& user_orders() const noexcept { return user_orders_; }
    const std::deque<Note>& notes() const noexcept { return notes_; }
    std::int64_t user_shares() const noexcept { return shares_; }
    std::int64_t user_cash() const noexcept { return cash_; }

    // Does the book built from the feed equal the visible book of the exchange?
    bool same_books() const {
        if (!engine_) return false;
        const Book* mine = view_.book().book(kLocate);
        if (!mine) return false;
        for (const Side s : {Side::Buy, Side::Sell}) {
            std::vector<std::uint64_t> a, b;
            const auto list = [](std::vector<std::uint64_t>& v) {
                return [&v](std::int32_t key, const auto& level) {
                    v.push_back(static_cast<std::uint32_t>(key));
                    v.push_back(level.qty);
                    return true;
                };
            };
            mine->side(s).for_each(list(a));
            engine_->book(0).side(s).for_each(list(b));
            if (a != b) return false;
        }
        return true;
    }

private:
    template <class T>
    struct Late {  // arrives at `at`
        std::uint64_t at;
        T item;
    };
    struct Packet {
        std::uint8_t feed;  // 0 = A, 1 = B, 2 = a retransmission
        std::vector<std::uint8_t> bytes;
    };

    void start_engine() {
        engine_ = std::make_unique<MatchingEngine>(1, kMaxOrders);
        history_ = std::make_unique<net::MoldHistory>(1U << 16);
        packetizer_ = std::make_unique<net::MoldPacketizer>(kSession);
        match_no_ = 0;
        std::uint8_t m[itch::kMaxMessage];
        put(m, itch::encode_system(m, 'O', kOpen), false);
        put(m, itch::encode_directory(m, kLocate, names_[0].data(), kOpen), false);
        put(m, itch::encode_system(m, 'S', kOpen), false);
    }

    // ---- time ----
    std::uint64_t next_time() const noexcept {
        std::uint64_t t = std::min(next_beat_, next_check_);
        if (engine_ && !full()) t = std::min(t, next_order_);
        if (!commands_.empty()) t = std::min(t, commands_.front().at);
        if (!reports_.empty()) t = std::min(t, reports_.front().at);
        for (const auto& q : packets_)
            if (!q.empty()) t = std::min(t, q.front().at);
        if (!requests_.empty()) t = std::min(t, requests_.front().at);
        return t;
    }
    template <class Q>
    bool due(const Q& q) const noexcept {
        return !q.empty() && q.front().at <= now_;
    }

    void run_due() {
        if (engine_ && !full() && next_order_ <= now_) {
            execute(crowd_.next(now_, engine_->in_auction(0)));
            next_order_ = now_ + 1 + net_rng_() % (2 * kSecond / rate_);
        }
        while (due(commands_)) {
            const Command c = commands_.front().item;
            commands_.pop_front();
            execute(c);
        }
        while (due(requests_)) {
            const auto r = requests_.front().item;
            requests_.pop_front();
            answer(r.data());
        }
        while (due(reports_)) {
            const Event e = reports_.front().item;
            reports_.pop_front();
            if (e.owner == kUser || e.other_owner == kUser) on_user_report(e);
            if (e.owner == Maker::kOwner || e.other_owner == Maker::kOwner) maker_.on_report(e);
        }
        bool news = false;
        for (auto& q : packets_) {
            while (due(q)) {
                const Packet p = std::move(q.front().item);
                q.pop_front();
                news |= receive(p);
            }
        }
        if (next_beat_ <= now_) {
            next_beat_ = now_ + kHeartbeat;
            if (engine_)
                packetizer_->control(0, [&](const std::uint8_t* p, std::size_t n) { wire(p, n); });
        }
        if (next_check_ <= now_) {
            next_check_ = now_ + 5 * kMs;
            repair();
            news = true;
        }
        if (news)
            maker_.decide(view_.book(), kLocate,
                          maker_on_ && engine_ && !receiver_.in_gap() && !feed_silent(), now_,
                          [&](Command c) { send(c); });
    }

    // ---- exchange ----
    void send(Command c) {
        c.token = c.token ? c.token : ++user_token_;
        if (!engine_ || full()) return refuse(c);
        commands_.push_back({now_ + kOrderDelay, c});
    }
    // The exchange never saw it. Reason::None says "connection lost".
    void refuse(const Command& c) {
        Event e;
        e.type = EventType::Rejected;
        e.owner = c.owner;
        e.token = c.token;
        e.order_id = c.order_id;
        e.ts = now_;
        reports_.push_back({now_, e});
    }
    void execute(Command c) {
        if (!engine_ || full()) return refuse(c);
        c.ts = now_;
        journal_.push_back(c);  // first write it down, then do it
        engine_->process(c, [&](const Event& e) {
            crowd_.on_event(e);
            if (!Crowd::owns(e.owner) ||
                (e.type == EventType::Trade && !Crowd::owns(e.other_owner)))
                reports_.push_back({now_ + kOrderDelay, e});
            publish(e, true);
        });
        packetizer_->flush([&](const std::uint8_t* p, std::size_t n) { wire(p, n); });
    }
    void publish(const Event& e, bool send_it) {
        encode_event(e, names_, match_no_,
                     [&](const std::uint8_t* m, std::size_t n) { put(m, n, send_it); });
    }
    void put(const std::uint8_t* m, std::size_t n, bool send_it) {
        history_->push(m, n);
        last_seq_ = history_->next() - 1;
        packetizer_->add(m, n, [&](const std::uint8_t* p, std::size_t len) {
            if (send_it) wire(p, len);
        });
    }

    // ---- network ----
    bool lose(unsigned percent) { return now_ < cut_until_ || net_rng_() % 100 < percent; }
    void wire(const std::uint8_t* p, std::size_t n) {
        for (std::uint8_t f = 0; f < 2; ++f) {
            ++stats_.sent[f];
            if (lose(loss_[f])) {
                ++stats_.lost[f];
                continue;
            }
            packets_[f].push_back({now_ + kFeedDelay * (f + 1), {f, {p, p + n}}});
        }
    }
    void answer(const std::uint8_t* request) {
        if (!engine_) return;
        const net::MoldHeader h = net::read_mold_header(request);
        const std::uint64_t from = std::max(h.sequence, history_->oldest());
        const std::uint64_t to = std::min(h.sequence + h.count, history_->next());
        if (from >= to) return;
        net::MoldPacketizer again(kSession, from);
        const auto post = [&](const std::uint8_t* p, std::size_t n) {
            if (!lose(std::min(loss_[0], loss_[1])))
                packets_[2].push_back({now_ + kOrderDelay, {2, {p, p + n}}});
        };
        for (std::uint64_t s = from; s < to; ++s) {
            again.add((*history_)[s].data, (*history_)[s].len, post);
            ++stats_.resent;
        }
        again.flush(post);
    }

    // ---- trader's side ----
    bool receive(const Packet& p) {
        const bool was = receiver_.in_gap();
        if (p.feed < 2) heard_ = now_;
        const auto r =
            receiver_.on_packet(p.bytes.data(), p.bytes.size(),
                                [&](const std::uint8_t* m, std::size_t n) { view_.apply(m, n); });
        if (r == net::MoldStatus::Duplicate) ++stats_.duplicates;
        if (!was && receiver_.in_gap()) {
            ++stats_.gaps;
            gap_since_ = now_;
        } else if (was && !receiver_.in_gap()) {
            stats_.last_repair_ns = now_ - gap_since_;
        }
        if (receiver_.in_gap()) repair();
        return r == net::MoldStatus::Delivered;
    }
    void repair() {
        std::array<std::uint8_t, net::kMoldHeader> out;
        while (receiver_.make_request(out.data(), now_, kAskAgain)) {
            ++stats_.requests;
            if (engine_ && !lose(std::min(loss_[0], loss_[1])))
                requests_.push_back({now_ + kOrderDelay, out});
        }
    }

    // ---- the visitor's orders ----
    UserOrder* find(OrderId id) noexcept {
        for (UserOrder& o : user_orders_)
            if (o.id == id) return &o;
        return nullptr;
    }
    void on_user_report(const Event& e) {
        note(e);
        switch (e.type) {
            case EventType::Rested:
                user_orders_.push_back({e.order_id, e.side, e.price, e.leaves, e.qty});
                break;
            case EventType::Replenished:
                if (UserOrder* o = find(e.order_id)) {
                    o->id = e.other_id;
                    o->shown = e.qty;
                    o->left = e.leaves;
                }
                break;
            case EventType::Reduced:
                if (UserOrder* o = find(e.order_id)) {
                    o->left = e.leaves;
                    o->shown -= e.qty;
                }
                break;
            case EventType::Canceled:
            case EventType::Replaced: erase(e.order_id); break;
            case EventType::Trade:
                if (e.owner == kUser) trade(e.order_id, e.side, e);
                if (e.other_owner == kUser) trade(e.other_id, opposite(e.side), e);
                break;
            default: break;
        }
    }
    void trade(OrderId id, Side side, const Event& e) {
        const std::int64_t sign = side == Side::Buy ? 1 : -1;
        shares_ += sign * e.qty;
        cash_ -= sign * std::int64_t{e.price} * e.qty;
        if (UserOrder* o = find(id)) {
            o->left -= e.qty;
            o->shown -= std::min(o->shown, e.qty);
            if (o->left == 0) erase(id);
        }
    }
    void erase(OrderId id) {
        std::erase_if(user_orders_, [&](const UserOrder& o) { return o.id == id; });
    }
    void note(const Event& e) {
        notes_.push_back({++note_no_, e});
        if (notes_.size() > 60) notes_.pop_front();
    }

    static constexpr net::MoldSession kSession{'B', 'R', 'O', 'W', 'S', 'E', 'R', '0', '0', '1'};
    static constexpr std::uint64_t kOpen = 34'200 * kSecond;  // 9:30

    std::uint64_t now_ = kOpen, next_order_ = 0, next_beat_ = kOpen, next_check_ = kOpen;
    std::vector<Stock8> names_;
    // exchange
    std::unique_ptr<MatchingEngine> engine_;
    std::unique_ptr<net::MoldHistory> history_;
    std::unique_ptr<net::MoldPacketizer> packetizer_;
    std::vector<Command> journal_;
    std::uint64_t match_no_ = 0, last_seq_ = 0;
    Recovery recovery_;
    Crowd crowd_;
    unsigned rate_ = 80;
    // network. Every queue has one fixed delay, so it stays in order.
    std::mt19937_64 net_rng_;
    unsigned loss_[2] = {0, 0};
    std::uint64_t cut_until_ = 0;
    std::deque<Late<Command>> commands_;
    std::deque<Late<Event>> reports_;
    std::deque<Late<Packet>> packets_[3];
    std::deque<Late<std::array<std::uint8_t, net::kMoldHeader>>> requests_;
    FeedStats stats_;
    // trader
    net::MoldReceiver receiver_;
    FeedView view_;
    Maker maker_;
    bool maker_on_ = true;
    std::uint64_t heard_ = kOpen, gap_since_ = 0;
    // visitor
    std::vector<UserOrder> user_orders_;
    std::deque<Note> notes_;
    std::uint64_t note_no_ = 0, user_token_ = 1ULL << 40;
    std::int64_t shares_ = 0, cash_ = 0;
};

}  // namespace le::demo

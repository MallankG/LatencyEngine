#pragma once
// The market maker of the browser demo: the real strategy (make_quotes) and the
// real risk checks (RiskGate) with a simpler order handling than le_trader has.
// When a price must change it cancels, waits for the answer, then quotes again.
#include <functional>

#include "le/book/market_book.hpp"
#include "le/match/messages.hpp"
#include "le/trading/risk.hpp"
#include "le/trading/strategy.hpp"

namespace le::demo {

class Maker {
public:
    static constexpr OwnerId kOwner = 50;
    using Send = std::function<void(Command)>;

    struct Quote {
        enum class State : std::uint8_t { Idle, Pending, Live, Cancelling } state = State::Idle;
        OrderId id = 0;
        std::uint64_t token = 0;
        Price price = 0;
        Qty leaves = 0;
        bool open() const noexcept { return state != State::Idle; }
    };

    // `may_quote`: feed complete and alive, exchange up, switched on.
    void decide(const MarketBook& book, SymbolId locate, bool may_quote, std::uint64_t now,
                const Send& send) {
        Quotes want;
        if (may_quote && book.trading(locate)) {
            const Bbo b = without_own(book, locate);
            if (b.two_sided() && b.bid < b.ask) {
                const Price mid = b.bid + (b.ask - b.bid) / 2;
                reference_ = reference_ == 0 ? mid : reference_ + (mid - reference_) / 16;
                want = make_quotes(b, risk_.position(), params_);
            }
        }
        adjust(Side::Buy, want.bid, want.bid_qty, now, send);
        adjust(Side::Sell, want.ask, want.ask_qty, now, send);
    }

    void on_report(const Event& e) {
        switch (e.type) {
            case EventType::Accepted:
                if (Quote* q = by_token(e.token)) q->id = e.order_id;
                break;
            case EventType::Rested:
                if (Quote* q = by_id(e.order_id)) q->state = Quote::State::Live;
                break;
            case EventType::Trade: {
                fill(e.owner == kOwner ? by_id(e.order_id) : nullptr, e);
                fill(e.other_owner == kOwner ? by_id(e.other_id) : nullptr, e);
                break;
            }
            case EventType::Canceled:
                if (Quote* q = by_id(e.order_id)) close(*q);
                break;
            case EventType::Rejected:
                if (Quote* q = by_token(e.token)) {
                    if (q->state == Quote::State::Pending) close(*q);
                    // A refused cancel: the order traded just before. Its fill is on the way.
                    else if (q->state == Quote::State::Cancelling && e.reason == Reason::None)
                        q->state = Quote::State::Live;  // the line was cut: try again later
                }
                break;
            default: break;
        }
    }

    const Quote& quote(Side s) const noexcept { return quotes_[index_of(s)]; }
    std::int64_t position() const noexcept { return risk_.position(); }
    std::int64_t cash() const noexcept { return cash_; }
    std::uint64_t fills() const noexcept { return fills_; }
    std::uint64_t orders() const noexcept { return token_; }

private:
    Quote* by_id(OrderId id) noexcept {
        for (Quote& q : quotes_)
            if (q.open() && q.id == id) return &q;
        return nullptr;
    }
    Quote* by_token(std::uint64_t t) noexcept {
        for (Quote& q : quotes_)
            if (q.open() && q.token == t) return &q;
        return nullptr;
    }
    Side side_of(const Quote& q) const noexcept {
        return &q == &quotes_[0] ? Side::Buy : Side::Sell;
    }
    void close(Quote& q) noexcept {
        risk_.release(side_of(q), q.leaves);
        q = Quote{};
    }
    void fill(Quote* q, const Event& e) noexcept {
        if (!q) return;
        const Side s = side_of(*q);
        risk_.on_fill(s, e.qty);
        cash_ += (s == Side::Buy ? -1 : 1) * std::int64_t{e.price} * e.qty;
        ++fills_;
        q->leaves -= e.qty;
        if (q->leaves == 0) *q = Quote{};
    }
    // Prices without our own orders. Else we would follow ourselves.
    Bbo without_own(const MarketBook& book, SymbolId locate) const {
        Bbo b;
        const Book* k = book.book(locate);
        if (!k) return b;
        for (const Side s : {Side::Buy, Side::Sell}) {
            const Quote& own = quote(s);
            k->side(s).for_each([&](std::int32_t key, const auto& level) {
                const Price p = key_to_price(s, key);
                std::uint64_t qty = level.qty;
                if (own.state >= Quote::State::Live && own.price == p)
                    qty -= std::min<std::uint64_t>(qty, own.leaves);
                if (qty == 0) return true;
                (s == Side::Buy ? b.bid : b.ask) = p;
                (s == Side::Buy ? b.bid_qty : b.ask_qty) = qty;
                return false;
            });
        }
        return b;
    }
    void adjust(Side s, Price price, Qty qty, std::uint64_t now, const Send& send) {
        Quote& q = quotes_[index_of(s)];
        Command c;
        c.owner = kOwner;
        if (q.state == Quote::State::Live) {
            if (qty != 0 && q.price == price && q.leaves * 2 >= qty) return;
            c.type = CmdType::Cancel;
            c.order_id = q.id;
            c.token = q.token = ++token_;
            q.state = Quote::State::Cancelling;
            risk_.on_cancel_sent(now);
            return send(c);
        }
        if (q.open() || qty == 0) return;
        if (risk_.approve(s, qty, price, reference_, now) != RiskResult::Ok) return;
        c.side = s;
        c.ord = OrdType::PostOnly;
        c.qty = qty;
        c.price = price;
        c.token = ++token_;
        q = Quote{Quote::State::Pending, 0, c.token, price, qty};
        send(c);
    }

    MakerParams params_{
        .quote_qty = 200, .half_spread = 100, .skew_per_100 = 25, .max_position = 2'000};
    RiskGate risk_{{.max_order_qty = 1'000,
                    .max_position = 5'000,
                    .collar = 20'000,
                    .messages_per_second = 500,
                    .burst = 100},
                   1e9};
    Quote quotes_[2];
    Price reference_ = 0;
    std::int64_t cash_ = 0;
    std::uint64_t token_ = 0, fills_ = 0;
};

}  // namespace le::demo

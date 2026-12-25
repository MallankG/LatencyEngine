#pragma once
// Plays an ITCH file by its own time stamps, as if it were live. Works with
// Nasdaq's files (cut to a few stocks with le_itch_cut) and with make_day().
#include <algorithm>
#include <memory>
#include <stdexcept>

#include "le/demo/crowd.hpp"
#include "le/demo/feed_view.hpp"
#include "le/exchange/itch_encode.hpp"
#include "le/match/matching_engine.hpp"
#include "le/trading/strategy.hpp"

namespace le::demo {

// What our market maker MIGHT have earned. Old orders cannot react to ours, so
// this is an estimate: we count a fill only when the market traded at a price
// worse than our quote, because then ours would have been taken first.
struct PaperMaker {
    Quotes quote;
    std::int64_t position = 0, cash = 0;
    std::uint64_t fills = 0, next = 0;

    void on_trade(const Print& p) {
        if (p.side != 'B' && p.side != 'S') return;
        if (quote.bid_qty && p.price < quote.bid) fill(1, quote.bid, quote.bid_qty, p.qty);
        if (quote.ask_qty && p.price > quote.ask) fill(-1, quote.ask, quote.ask_qty, p.qty);
    }
    void requote(const Bbo& b, bool trading) {
        quote = trading ? make_quotes(b, position, params) : Quotes{};
    }

private:
    void fill(int sign, Price price, Qty& left, std::uint64_t traded) {
        const auto q = static_cast<Qty>(std::min<std::uint64_t>(left, traded));
        left -= q;
        position += sign * std::int64_t{q};
        cash -= sign * std::int64_t{price} * q;
        ++fills;
    }
    static constexpr MakerParams params{
        .quote_qty = 100, .half_spread = 100, .skew_per_100 = 50, .max_position = 1'000};
};

class Replay {
public:
    static constexpr std::uint64_t kCandle = 10 * kSecond;
    static constexpr std::uint64_t kRequote = 100 * kMs;

    // `data`: 2-byte big-endian length, then the message, again and again.
    explicit Replay(std::vector<std::uint8_t> data) : data_(std::move(data)) {
        // Check the whole file once, so that play() can trust it.
        std::uint32_t adds = 0;
        for (std::size_t at = 0; at + 2 <= data_.size();) {
            const std::size_t len = itch::load_be<std::uint16_t>(data_.data() + at);
            const std::uint8_t* m = data_.data() + at + 2;
            const bool all = at + 2 + len <= data_.size();
            if (!all && messages_ != 0 && len <= itch::kMaxMessage)
                break;  // the file was cut off in the middle of a message: use what is there
            if (!all || len == 0 || itch::message_size(m[0]) != len)
                throw std::invalid_argument("not an ITCH 5.0 file");
            const std::uint64_t ts = itch::load_be48(m + 5);
            if (ts < last_) throw std::invalid_argument("time runs backwards in this file");
            if (messages_ == 0) first_ = ts;
            last_ = ts;
            adds += m[0] == 'A' || m[0] == 'F' || m[0] == 'U';
            ++messages_;
            at += 2 + len;
            size_ = at;
        }
        if (messages_ == 0) throw std::invalid_argument("no messages in this file");
        max_orders_ = std::clamp(adds, 1'024U, 1U << 20);
        rewind();
    }

    void play(std::uint64_t until) {
        if (until < now_) rewind();
        while (at_ < size_) {
            const std::size_t len = itch::load_be<std::uint16_t>(data_.data() + at_);
            const std::uint8_t* m = data_.data() + at_ + 2;
            const std::uint64_t ts = itch::load_be48(m + 5);
            if (ts > until) break;
            view_->apply(m, len, [&](SymbolId loc, const Print& p) {
                if (PaperMaker* k = maker(loc)) k->on_trade(p);
            });
            requote(itch::load_be<std::uint16_t>(m + 1), ts);
            at_ += 2 + len;
            ++done_;
        }
        now_ = until;
    }

    const FeedView& view() const noexcept { return *view_; }
    PaperMaker* maker(SymbolId loc) noexcept {
        for (std::size_t i = 0; i < view_->stocks().size(); ++i)
            if (view_->stocks()[i].locate == loc) {
                if (makers_.size() <= i) makers_.resize(i + 1);
                return &makers_[i];
            }
        return nullptr;
    }
    std::uint64_t first() const noexcept { return first_; }
    std::uint64_t last() const noexcept { return last_; }
    std::uint64_t now() const noexcept { return now_; }
    std::uint64_t messages() const noexcept { return messages_; }
    std::uint64_t done() const noexcept { return done_; }

private:
    void rewind() {
        view_ = std::make_unique<FeedView>(max_orders_, kCandle);
        makers_.clear();
        at_ = 0;
        done_ = 0;
        now_ = 0;
    }
    void requote(SymbolId loc, std::uint64_t ts) {
        PaperMaker* k = maker(loc);
        if (!k || ts < k->next) return;
        k->next = ts + kRequote;
        k->requote(view_->book().bbo(loc), view_->book().trading(loc));
    }

    std::vector<std::uint8_t> data_;
    std::size_t size_ = 0, at_ = 0;
    std::uint64_t first_ = 0, last_ = 0, now_ = 0, messages_ = 0, done_ = 0;
    std::uint32_t max_orders_ = 0;
    std::unique_ptr<FeedView> view_;
    std::vector<PaperMaker> makers_;
};

// Made-up trading in Nasdaq's format: three invented companies, orders collect
// from 9:28, an opening auction at 9:30, then normal trading until 10:00.
inline std::vector<std::uint8_t> make_day(std::uint64_t seed, unsigned minutes = 30) {
    constexpr std::uint64_t kStart = (9 * 3600 + 28 * 60) * kSecond;
    constexpr std::uint64_t kOpen = (9 * 3600 + 30 * 60) * kSecond;
    const std::vector<Stock8> names{pad_ticker("ACME"), pad_ticker("BOLT"), pad_ticker("CRUX")};
    constexpr Price start[] = {1'874'200, 426'500, 95'800};
    MatchingEngine engine(names.size(), 65'536);
    std::vector<Crowd> crowds;
    for (std::size_t i = 0; i < names.size(); ++i)
        crowds.emplace_back(seed + i * 977, static_cast<SymbolId>(i), start[i], 500);

    std::vector<std::uint8_t> out;
    std::uint64_t match_no = 0;
    const auto put = [&](const std::uint8_t* m, std::size_t n) {
        out.push_back(static_cast<std::uint8_t>(n >> 8));
        out.push_back(static_cast<std::uint8_t>(n));
        out.insert(out.end(), m, m + n);
    };
    std::uint8_t m[itch::kMaxMessage];
    put(m, itch::encode_system(m, 'O', kStart));
    for (std::size_t i = 0; i < names.size(); ++i)
        put(m, itch::encode_directory(m, locate_of(static_cast<SymbolId>(i)), names[i].data(),
                                      kStart));
    const auto run = [&](const Command& c) {
        engine.process(c, [&](const Event& e) {
            for (Crowd& k : crowds) k.on_event(e);
            encode_event(e, names, match_no, put);
        });
    };
    const auto operate = [&](CmdType t, std::uint64_t ts) {
        for (std::size_t i = 0; i < names.size(); ++i) {
            Command c;
            c.type = t;
            c.owner = kOperator;
            c.symbol = static_cast<SymbolId>(i);
            c.ts = ts;
            run(c);
        }
    };
    operate(CmdType::StartAuction, kStart);
    std::mt19937_64 rng(seed ^ 0xC0FFEE);
    const std::uint64_t end = kOpen + minutes * 60ULL * kSecond;
    bool open = false;
    for (std::uint64_t ts = kStart; ts < end;) {
        if (!open && ts >= kOpen) {
            open = true;
            put(m, itch::encode_system(m, 'Q', kOpen));
            operate(CmdType::Uncross, kOpen);
        }
        run(crowds[static_cast<std::size_t>(rng() % crowds.size())].next(ts, !open));
        // Busiest right after the opening, then calmer: 4 to 12 ms between orders.
        const std::uint64_t mean =
            !open ? 40 * kMs : 4 * kMs + std::min<std::uint64_t>((ts - kOpen) / 60'000, 8 * kMs);
        ts += 1 + rng() % (2 * mean);
    }
    put(m, itch::encode_system(m, 'M', end));
    return out;
}

}  // namespace le::demo

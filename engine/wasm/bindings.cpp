// What the web page can call. State goes out as JSON text: easy to read in the
// browser's tools, and small enough to build 30 times per second.
#include <emscripten/emscripten.h>

#include <cinttypes>
#include <cstdio>
#include <memory>
#include <string>

#include "le/demo/cluster_demo.hpp"
#include "le/demo/golden.hpp"
#include "le/demo/replay.hpp"
#include "le/demo/simulator.hpp"
#include "le/itch/cut.hpp"

using namespace le;
using namespace le::demo;

namespace {

std::unique_ptr<Simulator> sim;
std::unique_ptr<Replay> rep;
std::unique_ptr<ClusterDemo> clu;
std::unique_ptr<itch::Cutter> cutter;
std::vector<std::uint8_t> kept;  // what the cutter has copied so far
std::string text;  // the last answer; valid until the next call

constexpr int kLevels = 14;
constexpr std::size_t kCandles = 180;

template <class T>
void num(T v) {
    text += std::to_string(v);
}
void key(const char* k) {
    if (text.back() != '{') text += ',';
    text += '"';
    text += k;
    text += "\":";
}
template <class T>
void field(const char* k, T v) {
    key(k);
    if constexpr (std::is_same_v<T, bool>) text += v ? "true" : "false";
    else num(v);
}
// 64-bit ids and hashes do not fit a JavaScript number, so they travel as text.
void big(const char* k, std::uint64_t v, bool hex = false) {
    char b[32];
    std::snprintf(b, sizeof b, hex ? "\"%016" PRIx64 "\"" : "\"%" PRIu64 "\"", v);
    key(k);
    text += b;
}
double seconds(std::uint64_t ns) { return static_cast<double>(ns) / 1e9; }

void row(std::initializer_list<double> values) {
    if (text.back() == ']') text += ',';
    text += '[';
    for (const double v : values) {
        if (text.back() != '[') text += ',';
        char b[32];
        std::snprintf(b, sizeof b, "%.15g", v);
        text += b;
    }
    text += ']';
}

void levels(const char* name, const Book* book, const OrderPool& pool, Side s) {
    key(name);
    text += '[';
    int left = kLevels;
    if (book)
        book->side(s).for_each([&](std::int32_t k, const auto& level) {
            int orders = 0;
            for (OrderIdx i = level.head; i != kNil; i = pool[i].next) ++orders;
            row({static_cast<double>(key_to_price(s, k)), static_cast<double>(level.qty),
                 static_cast<double>(orders)});
            return --left > 0;
        });
    text += ']';
}

void market(const FeedView& view, SymbolId loc) {
    const MarketBook& b = view.book();
    levels("bids", b.book(loc), b.pool(), Side::Buy);
    levels("asks", b.book(loc), b.pool(), Side::Sell);
    field("trading", b.trading(loc));
    const Stock* s = view.stock(loc);
    key("prints");
    text += '[';
    if (s)
        for (auto p = s->prints.rbegin(); p != s->prints.rend(); ++p)
            row({static_cast<double>(p->no), seconds(p->ts), static_cast<double>(p->price),
                 static_cast<double>(p->qty), static_cast<double>(p->side)});
    text += ']';
    key("candles");
    text += '[';
    if (s) {
        const std::size_t n = s->candles.size();
        for (std::size_t i = n > kCandles ? n - kCandles : 0; i < n; ++i) {
            const Candle& c = s->candles[i];
            row({seconds(c.start), static_cast<double>(c.open), static_cast<double>(c.high),
                 static_cast<double>(c.low), static_cast<double>(c.close),
                 static_cast<double>(c.volume)});
        }
    }
    text += ']';
    field("volume", s ? s->volume : 0);
    field("first", s ? s->first : 0);
    field("last", s ? s->last : 0);
    field("auctionPrice", s ? s->auction.price : 0);
    field("auctionShares", s ? s->auction.qty : 0);
}

}  // namespace

extern "C" {

// ------------------------------------------------------------- simulator
EMSCRIPTEN_KEEPALIVE void sim_new(double seed) {
    sim = std::make_unique<Simulator>(static_cast<std::uint64_t>(seed));
    sim->step(120 * kSecond);  // open on a market that has already traded for a while
}
EMSCRIPTEN_KEEPALIVE void sim_step(double ms) {
    sim->step(static_cast<std::uint64_t>(std::clamp(ms, 0.0, 1000.0) * 1e6));
}
EMSCRIPTEN_KEEPALIVE void sim_order(int side, int type, double qty, int price, double display) {
    const auto shares = [](double v) { return static_cast<Qty>(std::clamp(v, 0.0, 4e9)); };
    sim->user_order(side == 0 ? Side::Buy : Side::Sell, static_cast<OrdType>(type), shares(qty),
                    price, shares(display));
}
EMSCRIPTEN_KEEPALIVE void sim_cancel(const char* id) {
    sim->user_cancel(std::strtoull(id, nullptr, 10));
}
EMSCRIPTEN_KEEPALIVE void sim_replace(const char* id, double qty, int price) {
    sim->user_replace(std::strtoull(id, nullptr, 10), static_cast<Qty>(std::clamp(qty, 0.0, 4e9)),
                      price);
}
EMSCRIPTEN_KEEPALIVE void sim_auction(int start) { sim->auction(start != 0); }
EMSCRIPTEN_KEEPALIVE void sim_loss(int a, int b) {
    sim->set_loss(static_cast<unsigned>(std::max(a, 0)), static_cast<unsigned>(std::max(b, 0)));
}
EMSCRIPTEN_KEEPALIVE void sim_cut(double ms) {
    sim->cut_feeds(static_cast<std::uint64_t>(std::clamp(ms, 0.0, 10'000.0) * 1e6));
}
EMSCRIPTEN_KEEPALIVE void sim_crash() { sim->crash(); }
EMSCRIPTEN_KEEPALIVE void sim_restart() { sim->restart(); }
EMSCRIPTEN_KEEPALIVE void sim_maker(int on) { sim->set_maker(on != 0); }
EMSCRIPTEN_KEEPALIVE void sim_rate(int per_second) {
    sim->set_rate(static_cast<unsigned>(std::max(per_second, 1)));
}

EMSCRIPTEN_KEEPALIVE const char* sim_state() {
    const Simulator& s = *sim;
    text = "{";
    field("time", seconds(s.now()));
    field("down", s.down());
    field("auction", s.in_auction());
    field("full", s.full());
    field("published", s.published());
    field("received", s.received());
    field("gap", s.in_gap());
    field("silent", s.feed_silent());
    field("same", s.published() == s.received() && s.same_books());
    field("journal", s.journaled());
    market(s.view(), Simulator::kLocate);

    const auto& f = s.feed();
    key("feed");
    text += '{';
    field("sentA", f.sent[0]);
    field("lostA", f.lost[0]);
    field("sentB", f.sent[1]);
    field("lostB", f.lost[1]);
    field("duplicates", f.duplicates);
    field("gaps", f.gaps);
    field("requests", f.requests);
    field("resent", f.resent);
    field("repairMs", static_cast<double>(f.last_repair_ns) / 1e6);
    text += '}';

    const Maker& m = s.maker();
    key("maker");
    text += '{';
    field("on", s.maker_on());
    field("position", m.position());
    field("cash", m.cash());
    field("fills", m.fills());
    field("orders", m.orders());
    for (const Side side : {Side::Buy, Side::Sell}) {
        const auto& q = m.quote(side);
        const bool live = q.state >= Maker::Quote::State::Live;
        field(side == Side::Buy ? "bid" : "ask", live ? q.price : 0);
        field(side == Side::Buy ? "bidQty" : "askQty", live ? q.leaves : 0);
    }
    text += '}';

    key("user");
    text += '{';
    field("position", s.user_shares());
    field("cash", s.user_cash());
    key("orders");
    text += '[';
    for (const auto& o : s.user_orders()) {
        if (text.back() == '}') text += ',';
        text += '{';
        big("id", o.id);
        field("side", static_cast<int>(o.side));
        field("price", o.price);
        field("left", o.left);
        field("shown", o.shown);
        text += '}';
    }
    text += ']';
    key("notes");
    text += '[';
    for (auto n = s.notes().rbegin(); n != s.notes().rend(); ++n) {
        const Event& e = n->event;
        const bool resting = e.owner == Simulator::kUser;
        if (text.back() == '}') text += ',';
        text += '{';
        field("no", n->no);
        field("time", seconds(e.ts));
        field("type", static_cast<int>(e.type));
        field("reason", static_cast<int>(e.reason));
        field("side", static_cast<int>(resting ? e.side : opposite(e.side)));
        field("price", e.price);
        field("qty", e.qty);
        field("leaves", e.leaves);
        field("auction", e.auction != 0);
        text += '}';
    }
    text += "]}";

    const auto& r = s.recovery();
    key("recovery");
    text += '{';
    field("commands", r.commands);
    big("before", r.before, true);
    big("after", r.after, true);
    text += "}}";
    return text.c_str();
}

// ---------------------------------------------------------------- replay
// Both return an empty text, or what is wrong.
EMSCRIPTEN_KEEPALIVE const char* rep_make(double seed) {
    text.clear();
    rep.reset();  // free the old day first
    rep = std::make_unique<Replay>(make_day(static_cast<std::uint64_t>(seed)));
    return text.c_str();
}
EMSCRIPTEN_KEEPALIVE const char* rep_load(const std::uint8_t* data, std::size_t size) {
    text.clear();
    try {
        rep = std::make_unique<Replay>(std::vector<std::uint8_t>(data, data + size));
    } catch (const std::exception& e) {
        text = e.what();
    }
    return text.c_str();
}
EMSCRIPTEN_KEEPALIVE void rep_play(double until_seconds) {
    rep->play(static_cast<std::uint64_t>(std::max(until_seconds, 0.0) * 1e9));
}
EMSCRIPTEN_KEEPALIVE const char* rep_state(int locate) {
    const auto loc = static_cast<SymbolId>(locate);
    text = "{";
    field("time", seconds(rep->now()));
    field("start", seconds(rep->first()));
    field("end", seconds(rep->last()));
    field("messages", rep->messages());
    field("done", rep->done());
    key("stocks");
    text += '[';
    for (const Stock& s : rep->view().stocks()) {
        if (text.back() == '}') text += ',';
        text += "{\"name\":\"";
        for (const char c : s.name)  // from a file, so do not trust it
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.') text += c;
        text += "\",\"locate\":";
        num(s.locate);
        text += '}';
    }
    text += ']';
    market(rep->view(), loc);
    key("maker");
    text += '{';
    if (const PaperMaker* m = rep->maker(loc)) {
        field("position", m->position);
        field("cash", m->cash);
        field("fills", m->fills);
        field("bid", m->quote.bid_qty ? m->quote.bid : 0);
        field("ask", m->quote.ask_qty ? m->quote.ask : 0);
        field("bidQty", m->quote.bid_qty);
        field("askQty", m->quote.ask_qty);
    }
    text += "}}";
    return text.c_str();
}

// Copies stocks out of a big day file that comes in pieces.
EMSCRIPTEN_KEEPALIVE void cut_new(const char* stocks, double until_seconds) {
    std::vector<std::string> names(1);
    for (const char* c = stocks; *c; ++c) {
        if (*c == ',') names.emplace_back();
        else names.back() += *c;
    }
    kept = {};
    cutter = std::make_unique<itch::Cutter>(
        std::move(names), static_cast<std::uint64_t>(std::max(until_seconds, 0.0) * 1e9));
}
EMSCRIPTEN_KEEPALIVE const char* cut_push(const std::uint8_t* data, std::size_t size) {
    bool more = false;
    const char* wrong = "";
    try {
        more = cutter->push(data, size, [](const std::uint8_t* b, std::size_t n) {
            kept.insert(kept.end(), b, b + n);
        });
    } catch (const std::bad_alloc&) {
        wrong = "too much data for the browser, choose fewer stocks";
    } catch (const std::exception& e) {
        wrong = e.what();
    }
    text = "{";
    field("more", more);
    field("time", seconds(cutter->now()));
    field("found", cutter->result().found.size());
    field("size", kept.size());
    key("wrong");
    text += '"';
    text += wrong;
    text += "\"}";
    return text.c_str();
}
EMSCRIPTEN_KEEPALIVE const std::uint8_t* cut_data() { return kept.data(); }
EMSCRIPTEN_KEEPALIVE void cut_free() {
    cutter.reset();
    kept = {};
}

// The same run as DemoGolden in tests/test_demo.cpp, and what it must give.
EMSCRIPTEN_KEEPALIVE const char* golden() {
    const Golden g = golden_run();
    text = "{";
    big("engine", g.engine);
    big("day", g.day);
    field("cash", g.cash);
    big("wantEngine", kGoldenEngine);
    big("wantDay", kGoldenDay);
    field("wantCash", kGoldenCash);
    text += "}";
    return text.c_str();
}

// ------------------------------------------------------------- three exchanges
EMSCRIPTEN_KEEPALIVE void clu_new(double seed) {
    clu = std::make_unique<ClusterDemo>(static_cast<std::uint64_t>(seed));
    clu->step(25 * kSecond);  // open with a leader and some orders
}
EMSCRIPTEN_KEEPALIVE void clu_step(double ms) {
    clu->step(static_cast<std::uint64_t>(std::clamp(ms, 0.0, 1000.0) * 1e6));
}
EMSCRIPTEN_KEEPALIVE void clu_power(int machine, int on) {
    clu->power(static_cast<std::size_t>(std::clamp(machine, 0, 2)), on != 0);
}
EMSCRIPTEN_KEEPALIVE void clu_order(int side, double qty, int price) {
    (void)clu->order(side == 0 ? Side::Buy : Side::Sell, static_cast<Qty>(std::clamp(qty, 1.0, 1e6)), price);
}
EMSCRIPTEN_KEEPALIVE const char* clu_state() {
    text = "{";
    field("time", seconds(clu->now()));
    field("leader", clu->leader());
    field("silent", seconds(clu->silence()));
    field("messages", clu->feed_messages());
    field("asked", clu->feed_asked());
    field("again", clu->sent_again());
    key("machines");
    text += '[';
    for (std::size_t i = 0; i < ClusterDemo::kMachines; ++i) {
        if (i != 0) text += ',';
        text += '{';
        const auto* n = clu->node(i);
        field("up", n != nullptr);
        field("leading", n != nullptr && n->raft().leading());
        field("ready", n != nullptr && n->ready());
        field("term", clu->disk(i).term());
        field("journal", clu->disk(i).last());
        field("agreed", n ? n->raft().commit() : 0);
        field("applied", n ? n->replica().applied() : 0);
        field("resting", n ? n->replica().engine().pool().live() : 0U);
        key("same");
        text += '[';
        for (std::size_t j = 0; j < ClusterDemo::kMachines; ++j) {
            if (j != 0) text += ',';
            num(n && clu->is_up(j) ? clu->same_books(i, j) : -1);
        }
        text += "]}";
    }
    text += ']';
    key("moving");
    text += '[';
    for (const auto& m : clu->moving())
        row({static_cast<double>(m.from), static_cast<double>(m.to),
             static_cast<double>(clu->now() - m.start) / static_cast<double>(m.end - m.start),
             static_cast<double>(m.kind)});
    text += ']';
    key("orders");
    text += '[';
    int left = 12;
    for (auto o = clu->my_orders().rbegin(); o != clu->my_orders().rend() && left-- > 0; ++o)
        row({static_cast<double>(o->token), static_cast<double>(o->side == Side::Sell), static_cast<double>(o->price),
             static_cast<double>(o->qty), static_cast<double>(o->filled), static_cast<double>(o->state),
             static_cast<double>(o->answers)});
    text += ']';
    key("news");
    text += '[';
    for (auto n = clu->news().rbegin(); n != clu->news().rend(); ++n)
        row({static_cast<double>(n->no), seconds(n->at), static_cast<double>(n->what), static_cast<double>(n->machine),
             static_cast<double>(n->term)});
    text += ']';
    key("market");
    text += '{';
    market(clu->view(), locate_of(0));
    text += "}}";
    return text.c_str();
}
}

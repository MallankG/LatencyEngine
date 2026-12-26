// ITCH codec: hand-written wire bytes, round trips, and malformed input.
// Every message is parsed from a heap buffer of its exact size, so
// AddressSanitizer catches a read even one byte past the end.
#include <gtest/gtest.h>

#include <array>
#include <random>
#include <string>
#include <vector>

#include "le/exchange/itch_encode.hpp"
#include "le/itch/codec.hpp"

namespace {
using namespace le;
using itch::ParseResult;
using Bytes = std::vector<std::uint8_t>;

struct Recorder {  // remembers the last callback
    std::string what;
    SymbolId sym = 0;
    OrderId id = 0, new_id = 0;
    Side side = Side::Buy;
    Qty qty = 0;
    Price price = 0;
    std::uint64_t ts = 0;
    char code = 0;
    std::string stock;

    void on_system(char c, std::uint64_t t) { what += "system", code = c, ts = t; }
    void on_trading_action(SymbolId s, char state, std::uint64_t t) {
        what += "action", sym = s, code = state, ts = t;
    }
    void on_directory(SymbolId s, const char* st) {
        what += "directory", sym = s, stock.assign(st, 8);
    }
    void on_add(SymbolId s, OrderId i, Side d, Qty q, Price p, std::uint64_t t) {
        what += "add", sym = s, id = i, side = d, qty = q, price = p, ts = t;
    }
    void on_execute(OrderId i, Qty q, std::uint64_t t) {
        what += "execute", id = i, qty = q, ts = t;
    }
    void on_cancel(OrderId i, Qty q, std::uint64_t t) { what += "cancel", id = i, qty = q, ts = t; }
    void on_delete(OrderId i, std::uint64_t t) { what += "delete", id = i, ts = t; }
    void on_replace(OrderId o, OrderId n, Qty q, Price p, std::uint64_t t) {
        what += "replace", id = o, new_id = n, qty = q, price = p, ts = t;
    }
};

ParseResult parse(const Bytes& b, Recorder& r) {
    const Bytes exact(b.begin(), b.end());
    return itch::parse(exact.data(), exact.size(), r);
}
Recorder decode(const Bytes& b) {
    Recorder r;
    EXPECT_EQ(parse(b, r), ParseResult::Ok);
    return r;
}
Bytes operator+(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }

// type, locate 0x0102, tracking 0x0304, timestamp 0x0A0B0C0D0E0F
Bytes header(char type) {
    return {static_cast<std::uint8_t>(type), 1, 2, 3, 4, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
}
constexpr std::uint64_t kTs = 0x0A0B0C0D0E0FULL;
const Bytes kId = {0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18};
constexpr OrderId kIdValue = 0x1112131415161718ULL;
const Bytes kQty = {0x00, 0x01, 0x02, 0x03};
constexpr Qty kQtyValue = 0x00010203;
const Bytes kPrice = {0x00, 0x16, 0xE3, 0x60};  // $150.0000
constexpr Price kPriceValue = 1'500'000;

Bytes add_message(char side = 'B') {
    return header('A') + kId + text(std::string(1, side)) + kQty + text("AAPL    ") + kPrice;
}
Bytes replace_message() {
    return header('U') + kId + Bytes{0, 0, 0, 0, 0, 0, 0, 9} + kQty + kPrice;
}

TEST(Itch, AddOrder) {
    for (const char side : {'B', 'S'}) {
        const Recorder r = decode(add_message(side));
        EXPECT_EQ(r.what, "add");
        EXPECT_EQ(r.sym, 0x0102);
        EXPECT_EQ(r.id, kIdValue);
        EXPECT_EQ(r.side, side == 'B' ? Side::Buy : Side::Sell);
        EXPECT_EQ(r.qty, kQtyValue);
        EXPECT_EQ(r.price, kPriceValue);
        EXPECT_EQ(r.ts, kTs);
    }
}
TEST(Itch, AddOrderWithParticipant) {
    Bytes b = add_message() + text("GSCO");
    b[0] = 'F';
    const Recorder r = decode(b);
    EXPECT_EQ(r.what, "add");
    EXPECT_EQ(r.id, kIdValue);
    EXPECT_EQ(r.price, kPriceValue);
}
TEST(Itch, ExecuteCancelDelete) {
    const Bytes match = {0, 0, 0, 0, 0, 0, 0, 1};
    for (const auto& [bytes, what] :
         {std::pair{header('E') + kId + kQty + match, "execute"},
          std::pair{header('C') + kId + kQty + match + text("Y") + kPrice, "execute"},
          std::pair{header('X') + kId + kQty, "cancel"}}) {
        const Recorder r = decode(bytes);
        EXPECT_EQ(r.what, what);
        EXPECT_EQ(r.id, kIdValue);
        EXPECT_EQ(r.qty, kQtyValue);
        EXPECT_EQ(r.ts, kTs);
    }
    const Recorder d = decode(header('D') + kId);
    EXPECT_EQ(d.what, "delete");
    EXPECT_EQ(d.id, kIdValue);
    EXPECT_EQ(d.ts, kTs);
}
TEST(Itch, Replace) {
    const Recorder r = decode(replace_message());
    EXPECT_EQ(r.what, "replace");
    EXPECT_EQ(r.id, kIdValue);
    EXPECT_EQ(r.new_id, 9U);
    EXPECT_EQ(r.qty, kQtyValue);
    EXPECT_EQ(r.price, kPriceValue);
}
struct TradeRecorder : Recorder {  // also asks for the full details of each trade
    std::uint64_t match_no = 0, cross_qty = 0;
    bool printable = false;
    void on_execute_at(OrderId i, Qty q, Price p, bool pr, std::uint64_t m, std::uint64_t t) {
        what += "execute_at", id = i, qty = q, price = p, printable = pr, match_no = m, ts = t;
    }
    void on_trade(SymbolId s, Side d, Qty q, Price p, std::uint64_t m, std::uint64_t t) {
        what += "trade", sym = s, side = d, qty = q, price = p, match_no = m, ts = t;
    }
    void on_cross(SymbolId s, std::uint64_t q, Price p, char c, std::uint64_t m, std::uint64_t t) {
        what += "cross", sym = s, cross_qty = q, price = p, code = c, match_no = m, ts = t;
    }
};
static_assert(itch::WantsExecuteAt<TradeRecorder> && !itch::WantsExecuteAt<Recorder>);
static_assert(itch::WantsTrade<TradeRecorder> && !itch::WantsTrade<Recorder>);
static_assert(itch::WantsCross<TradeRecorder> && !itch::WantsCross<Recorder>);

TEST(Itch, FullTradeDetailsForHandlersThatAsk) {
    const Bytes match = {0, 0, 0, 0, 0, 0, 1, 2};
    const auto full = [](const Bytes& b, ParseResult want = ParseResult::Ok) {
        TradeRecorder r;
        EXPECT_EQ(itch::parse(b.data(), b.size(), r), want);
        return r;
    };
    for (const char printable : {'Y', 'N'}) {
        const TradeRecorder r =
            full(header('C') + kId + kQty + match + text(std::string(1, printable)) + kPrice);
        EXPECT_EQ(r.what, "execute_at");  // instead of "execute", not as well
        EXPECT_EQ(r.id, kIdValue);
        EXPECT_EQ(r.qty, kQtyValue);
        EXPECT_EQ(r.price, kPriceValue);
        EXPECT_EQ(r.printable, printable == 'Y');
        EXPECT_EQ(r.match_no, 0x0102U);
        EXPECT_EQ(r.ts, kTs);
    }
    const auto hidden = [&](char side, const Bytes& price) {
        return header('P') + kId + text(std::string(1, side)) + kQty + text("AAPL    ") + price +
               match;
    };
    for (const char side : {'B', 'S'}) {
        const TradeRecorder r = full(hidden(side, kPrice));
        EXPECT_EQ(r.what, "trade");
        EXPECT_EQ(r.sym, 0x0102);
        EXPECT_EQ(r.side, side == 'B' ? Side::Buy : Side::Sell);
        EXPECT_EQ(r.qty, kQtyValue);
        EXPECT_EQ(r.price, kPriceValue);
        EXPECT_EQ(r.match_no, 0x0102U);
        EXPECT_EQ(r.ts, kTs);
    }
    const Bytes big = {0, 0, 0, 1, 0, 0, 0, 0};  // more shares than fit in 32 bits
    const TradeRecorder q =
        full(header('Q') + big + text("AAPL    ") + kPrice + match + text("O"));
    EXPECT_EQ(q.what, "cross");
    EXPECT_EQ(q.sym, 0x0102);
    EXPECT_EQ(q.cross_qty, 1ULL << 32);
    EXPECT_EQ(q.price, kPriceValue);
    EXPECT_EQ(q.code, 'O');
    EXPECT_EQ(q.match_no, 0x0102U);

    const Bytes negative = {0x80, 0, 0, 0};
    for (const Bytes& bad : {hidden('?', kPrice), hidden('B', negative),
                             header('C') + kId + kQty + match + text("Y") + negative,
                             header('Q') + big + text("AAPL    ") + negative + match + text("O")})
        EXPECT_EQ(full(bad, ParseResult::BadField).what, "");
    // The other messages reach such a handler as before.
    EXPECT_EQ(full(header('E') + kId + kQty + match).what, "execute");
    // A handler that does not ask never hears about them.
    EXPECT_EQ(decode(hidden('B', kPrice)).what, "");
    EXPECT_EQ(decode(header('Q') + big + text("AAPL    ") + kPrice + match + text("O")).what, "");
}
TEST(Itch, SystemEventAndDirectory) {
    const Recorder s = decode(header('S') + text("Q"));
    EXPECT_EQ(s.what, "system");
    EXPECT_EQ(s.code, 'Q');
    EXPECT_EQ(s.ts, kTs);
    const Recorder d = decode(header('R') + text("MSFT    ") + Bytes(20, ' '));
    EXPECT_EQ(d.what, "directory");
    EXPECT_EQ(d.sym, 0x0102);
    EXPECT_EQ(d.stock, "MSFT    ");
}

TEST(Itch, TradingAction) {
    const Recorder r = decode(header('H') + text("MSFT    ") + text("Q ") + text("    "));
    EXPECT_EQ(r.what, "action");
    EXPECT_EQ(r.sym, 0x0102);
    EXPECT_EQ(r.code, 'Q');
    EXPECT_EQ(r.ts, kTs);
}

TEST(Itch, EncodeThenParseGivesTheSameValues) {
    std::mt19937_64 rng(4);
    std::array<std::uint8_t, itch::kMaxMessage> buf{};
    for (int i = 0; i < 20'000; ++i) {
        const auto sym = static_cast<SymbolId>(rng());
        const OrderId id = rng(), id2 = rng();
        const auto qty = static_cast<Qty>(1 + rng() % 0xFFFFFFFFULL);
        const auto price = static_cast<Price>(1 + rng() % 2'000'000'000);
        const std::uint64_t ts = rng() >> 16;  // 48 bits on the wire
        const Side side = rng() % 2 ? Side::Buy : Side::Sell;
        const auto round_trip = [&](std::size_t n) {
            EXPECT_EQ(n, itch::message_size(buf[0]));
            const Bytes exact(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n));
            return decode(exact);
        };
        Recorder r =
            round_trip(itch::encode_add(buf.data(), sym, id, side, qty, "TEST    ", price, ts));
        ASSERT_TRUE(r.what == "add" && r.sym == sym && r.id == id && r.side == side &&
                    r.qty == qty && r.price == price && r.ts == ts);
        r = round_trip(itch::encode_execute(buf.data(), sym, id, qty, id2, ts));
        ASSERT_TRUE(r.what == "execute" && r.id == id && r.qty == qty && r.ts == ts);
        r = round_trip(
            itch::encode_execute_with_price(buf.data(), sym, id, qty, id2, price, ts));
        ASSERT_TRUE(r.what == "execute" && r.id == id && r.qty == qty && r.ts == ts);
        r = round_trip(itch::encode_trading_action(buf.data(), sym, "TEST    ", 'Q', ts));
        ASSERT_TRUE(r.what == "action" && r.sym == sym && r.code == 'Q' && r.ts == ts);
        r = round_trip(itch::encode_cancel(buf.data(), sym, id, qty, ts));
        ASSERT_TRUE(r.what == "cancel" && r.id == id && r.qty == qty && r.ts == ts);
        r = round_trip(itch::encode_delete(buf.data(), sym, id, ts));
        ASSERT_TRUE(r.what == "delete" && r.id == id && r.ts == ts);
        r = round_trip(itch::encode_replace(buf.data(), sym, id, id2, qty, price, ts));
        ASSERT_TRUE(r.what == "replace" && r.id == id && r.new_id == id2 && r.qty == qty &&
                    r.price == price && r.ts == ts);
        r = round_trip(itch::encode_system(buf.data(), 'O', ts));
        ASSERT_TRUE(r.what == "system" && r.code == 'O' && r.ts == ts);
        r = round_trip(itch::encode_directory(buf.data(), sym, "BRK.A   ", ts));
        ASSERT_TRUE(r.what == "directory" && r.sym == sym && r.stock == "BRK.A   ");
    }
}

TEST(Itch, EncodersProduceTheDocumentedBytes) {
    std::array<std::uint8_t, itch::kMaxMessage> buf{};
    const auto n = itch::encode_add(buf.data(), 0x0102, kIdValue, Side::Buy, kQtyValue, "AAPL    ",
                                    kPriceValue, kTs);
    Bytes want = add_message();
    want[3] = want[4] = 0;  // we always send tracking number 0
    EXPECT_EQ(Bytes(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n)), want);
}

// Which public messages each engine event becomes, byte for byte.
std::vector<Bytes> published(const Event& e) {
    std::vector<Bytes> out;
    std::uint64_t match_no = 0x41;
    encode_event(e, {pad_ticker("OTHER"), pad_ticker("AAPL")}, match_no,
                 [&](const std::uint8_t* m, std::size_t n) { out.emplace_back(m, m + n); });
    return out;
}
Bytes header_of(char type) {  // symbol 1 is locate 2; tracking number 0
    Bytes h = header(type);
    h[1] = 0, h[2] = 2, h[3] = h[4] = 0;
    return h;
}
Event sample(EventType t) {
    Event e;
    e.type = t;
    e.symbol = 1;
    e.order_id = kIdValue;
    e.other_id = 9;
    e.qty = kQtyValue;
    e.price = kPriceValue;
    e.ts = kTs;
    return e;
}
const Bytes kNine = {0, 0, 0, 0, 0, 0, 0, 9}, kMatch = {0, 0, 0, 0, 0, 0, 0, 0x42};

TEST(ItchEncode, AReplenishedIcebergLooksLikeANewOrder) {
    Event e = sample(EventType::Replenished);
    e.leaves = 5'000'000;  // the hidden size must not leak
    EXPECT_EQ(published(e), (std::vector<Bytes>{header_of('A') + kNine + text("B") + kQty +
                                                text("AAPL    ") + kPrice}));
}
TEST(ItchEncode, ANormalTradeShowsOnlyTheRestingOrder) {
    EXPECT_EQ(published(sample(EventType::Trade)),
              (std::vector<Bytes>{header_of('E') + kId + kQty + kMatch}));
}
TEST(ItchEncode, AnAuctionTradeShowsBothOrders) {
    Event e = sample(EventType::Trade);
    e.auction = 1;
    const Bytes rest = kQty + kMatch + text("N") + kPrice;
    EXPECT_EQ(published(e), (std::vector<Bytes>{header_of('C') + kId + rest,
                                                header_of('C') + kNine + rest}));
}
TEST(ItchEncode, AuctionStartAndEnd) {
    const auto action = [](const char* state) {
        return header_of('H') + text("AAPL    ") + text(state) + text("     ");
    };
    EXPECT_EQ(published(sample(EventType::AuctionStarted)), (std::vector<Bytes>{action("Q")}));
    EXPECT_EQ(published(sample(EventType::Uncrossed)),
              (std::vector<Bytes>{header_of('Q') + Bytes(4, 0) + kQty + text("AAPL    ") + kPrice +
                                      kMatch + text("H"),
                                  action("T")}));
}
TEST(ItchEncode, PrivateEventsStayPrivate) {
    for (const EventType t : {EventType::Accepted, EventType::Rejected, EventType::Canceled})
        EXPECT_TRUE(published(sample(t)).empty());  // Canceled with on_book = 0
    Event hidden_cut = sample(EventType::Reduced);
    hidden_cut.qty = 0;
    EXPECT_TRUE(published(hidden_cut).empty());
}

// Sizes copied from the Nasdaq TotalView-ITCH 5.0 specification.
constexpr std::pair<char, std::size_t> kSizes[] = {
    {'S', 12}, {'R', 39}, {'H', 25}, {'Y', 20}, {'L', 26}, {'V', 35}, {'W', 12}, {'K', 28},
    {'J', 35}, {'h', 21}, {'A', 36}, {'F', 40}, {'E', 31}, {'C', 36}, {'X', 23}, {'D', 19},
    {'U', 35}, {'P', 44}, {'Q', 40}, {'B', 19}, {'I', 50}, {'N', 20}, {'O', 48}};

TEST(Itch, OnlyTheExactLengthIsAccepted) {
    for (const auto& [type, size] : kSizes) {
        ASSERT_LE(size, itch::kMaxMessage);
        for (std::size_t len = 1; len <= itch::kMaxMessage + 10; ++len) {
            Bytes b(len, 1);
            b[0] = static_cast<std::uint8_t>(type);
            if (len > 19) b[19] = 'B';
            Recorder r;
            const auto want = len == size ? ParseResult::Ok : ParseResult::BadLength;
            ASSERT_EQ(parse(b, r), want) << type << " length " << len;
            if (len != size) {
                ASSERT_EQ(r.what, "") << "a bad message must not reach the handler";
            }
            itch::peek_order_id(Bytes(b.begin(), b.end()).data(), len);  // ASan: no over-read
        }
    }
}
TEST(Itch, EmptyAndUnknown) {
    Recorder r;
    EXPECT_EQ(parse({}, r), ParseResult::BadLength);
    std::size_t known = 0;
    for (int type = 0; type < 256; ++type) {
        const auto t = static_cast<std::uint8_t>(type);
        if (itch::message_size(t) != 0) {
            ++known;
            continue;
        }
        EXPECT_EQ(parse(Bytes(36, t), r), ParseResult::UnknownType);
        EXPECT_EQ(parse(Bytes(1, t), r), ParseResult::UnknownType);
    }
    EXPECT_EQ(known, std::size(kSizes));
    EXPECT_EQ(r.what, "");
}

TEST(Itch, BadFieldsAreRefused) {
    const auto spoiled = [](Bytes b, std::size_t at, const Bytes& with) {
        std::copy(with.begin(), with.end(), b.begin() + static_cast<std::ptrdiff_t>(at));
        Recorder r;
        const auto result = parse(b, r);
        EXPECT_EQ(r.what.empty(), result != ParseResult::Ok);
        return result;
    };
    const Bytes zero(4, 0), max_price = {0x77, 0x35, 0x94, 0x00},
                            too_big = {0x77, 0x35, 0x94, 0x01}, top_bit = {0x80, 0, 0, 0};
    for (int side = 0; side < 256; ++side)
        EXPECT_EQ(spoiled(add_message(), 19, {static_cast<std::uint8_t>(side)}),
                  side == 'B' || side == 'S' ? ParseResult::Ok : ParseResult::BadField);
    for (const auto& [msg, qty_at, price_at] :
         {std::tuple{add_message(), 20, 32}, std::tuple{replace_message(), 27, 31}}) {
        const auto q = static_cast<std::size_t>(qty_at), p = static_cast<std::size_t>(price_at);
        EXPECT_EQ(spoiled(msg, q, zero), ParseResult::BadField);
        EXPECT_EQ(spoiled(msg, p, zero), ParseResult::BadField);
        EXPECT_EQ(spoiled(msg, p, max_price), ParseResult::Ok);
        EXPECT_EQ(spoiled(msg, p, too_big), ParseResult::BadField);
        EXPECT_EQ(spoiled(msg, p, top_bit), ParseResult::BadField);  // negative as int32
    }
}

TEST(Itch, PeekFindsTheOrderId) {
    for (const auto& [type, size] : kSizes) {
        const Bytes b = header(type) + kId + Bytes(40, 0);
        const bool about_an_order = std::string("AFECXDU").find(type) != std::string::npos;
        EXPECT_EQ(itch::peek_order_id(b.data(), size), about_an_order ? kIdValue : 0U) << type;
    }
    EXPECT_EQ(itch::peek_order_id(nullptr, 0), 0U);
}

TEST(Itch, RandomBytesNeverCrash) {
    std::mt19937_64 rng(5);
    for (int i = 0; i < 200'000; ++i) {
        const auto& [type, size] = kSizes[rng() % std::size(kSizes)];
        Bytes b(rng() % 4 ? size : rng() % 60);
        for (auto& x : b) x = static_cast<std::uint8_t>(rng());
        if (!b.empty() && rng() % 4) b[0] = static_cast<std::uint8_t>(type);
        Recorder r;
        const auto result = itch::parse(b.data(), b.size(), r);
        ASSERT_TRUE(result == ParseResult::Ok || r.what.empty());
    }
}
}  // namespace

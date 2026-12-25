// libFuzzer: arbitrary bytes into the ITCH parser and MarketBook. The input is
// used twice: as one raw message, and as a recipe for a stream of mostly valid
// messages (pure random bytes almost never form a valid add order).
#include <cstdlib>
#include <set>
#include <vector>

#include "le/book/market_book.hpp"

namespace {
using namespace le;

void require(bool ok) {
    if (!ok) std::abort();
}

// Checks field ranges the parser promises, and that re-encoding gives the
// same bytes back (all fields we do not decode are masked out).
struct Checker {
    const std::uint8_t* in;
    std::uint8_t out[itch::kMaxMessage] = {};

    SymbolId locate() const { return itch::load_be<std::uint16_t>(in + 1); }
    void same(std::size_t from, std::size_t to) const {
        require(std::memcmp(in + from, out + from, to - from) == 0);
    }
    void on_system(char code, std::uint64_t ts) {
        itch::encode_system(out, code, ts);
        same(5, 12);
    }
    void on_trading_action(SymbolId s, char state, std::uint64_t ts) {
        itch::encode_trading_action(out, s, reinterpret_cast<const char*>(in + 11), state, ts);
        same(1, 3);
        same(5, 20);
    }
    void on_directory(SymbolId s, const char* stock8) {
        itch::encode_directory(out, s, stock8, 0);
        same(0, 3);
        same(11, 19);
    }
    void on_add(SymbolId s, OrderId id, Side side, Qty q, Price p, std::uint64_t ts) {
        require(q > 0 && p > 0 && p <= kMaxPrice);
        itch::encode_add(out, s, id, side, q, reinterpret_cast<const char*>(in + 24), p, ts);
        same(1, 3);
        same(5, 36);
    }
    void on_execute(OrderId id, Qty q, std::uint64_t ts) {
        itch::encode_execute(out, locate(), id, q, 0, ts);
        same(5, 23);
    }
    void on_cancel(OrderId id, Qty q, std::uint64_t ts) {
        itch::encode_cancel(out, locate(), id, q, ts);
        same(5, 23);
    }
    void on_delete(OrderId id, std::uint64_t ts) {
        itch::encode_delete(out, locate(), id, ts);
        same(5, 19);
    }
    void on_replace(OrderId a, OrderId b, Qty q, Price p, std::uint64_t ts) {
        require(q > 0 && p > 0 && p <= kMaxPrice);
        itch::encode_replace(out, locate(), a, b, q, p, ts);
        same(5, 35);
    }
};

struct Reader {
    const std::uint8_t* p;
    std::size_t left;
    std::uint8_t u8() { return left ? (--left, *p++) : std::uint8_t{0}; }
    std::uint32_t u32() {
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v = v << 8 | u8();
        return v;
    }
};

std::vector<std::uint8_t> next_message(Reader& r) {
    std::uint8_t buf[itch::kMaxMessage] = {};
    std::size_t n = 0;
    const std::uint8_t op = r.u8();
    const auto symbol = static_cast<SymbolId>(op >> 3 & 1);
    const OrderId id = r.u8() % 32;  // few ids: duplicates and unknown ids are common
    const auto qty = [&] { return Qty{r.u8()}; };
    const auto price = [&] {
        const std::uint8_t how = r.u8();
        if (how % 4 == 0) return static_cast<Price>(r.u32());               // anything
        if (how % 4 == 1) return static_cast<Price>(10'000 + r.u8());       // sub-penny
        return static_cast<Price>((1 + r.u8() * (how >> 2)) * kPennyTick);  // whole cents
    };
    switch (op % 8) {
        case 0:
        case 1:
        case 2: {
            const Qty q = qty();
            n = itch::encode_add(buf, symbol, id, op & 16 ? Side::Buy : Side::Sell, q, "TEST    ",
                                 price(), 0);
            break;
        }
        case 3: n = itch::encode_execute(buf, symbol, id, qty(), 0, 0); break;
        case 4: n = itch::encode_cancel(buf, symbol, id, qty(), 0); break;
        case 5: n = itch::encode_delete(buf, symbol, id, 0); break;
        case 6: {
            const OrderId new_id = r.u8() % 32;
            const Qty q = qty();
            n = itch::encode_replace(buf, symbol, id, new_id, q, price(), 0);
            break;
        }
        default:
            n = std::min<std::size_t>(r.u8() % (itch::kMaxMessage + 1), r.left);
            for (std::size_t i = 0; i < n; ++i) buf[i] = r.u8();
            break;
    }
    if (op >= 224 && n > 0) buf[r.u8() % n] = r.u8();  // sometimes corrupt a byte
    return std::vector<std::uint8_t>(buf, buf + n);
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Checker raw{data};
    itch::parse(data, size, raw);
    itch::peek_order_id(data, size);

    MarketBook book(16);  // tiny, so running out of space is common
    std::set<SymbolId> symbols;
    Reader r{data, size};
    while (r.left > 0) {
        const std::vector<std::uint8_t> msg = next_message(r);  // exact size for ASan
        Checker c{msg.data()};
        const auto result = itch::parse(msg.data(), msg.size(), c);
        book.prefetch_far(msg.data(), msg.size());
        book.prefetch_near(msg.data(), msg.size());
        require(book.apply(msg.data(), msg.size()) == result);
        if (result == itch::ParseResult::Ok) symbols.insert(c.locate());
    }
    std::size_t resting = 0;
    for (const SymbolId s : symbols) {
        const Book* b = book.book(s);
        if (!b) continue;
        for (const auto& side : b->sides) {
            require(side.check_invariants(book.pool()));
            side.for_each([&](std::int32_t, const Level& l) {
                for (OrderIdx i = l.head; i != kNil; i = book.pool()[i].next) ++resting;
                return true;
            });
        }
    }
    require(resting == book.pool().live());
    return 0;
}

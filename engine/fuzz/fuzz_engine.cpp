// libFuzzer: bytes -> commands. The fast engine and the reference engine must
// emit identical events; the ladders must keep their invariants.
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "le/baseline/reference_engine.hpp"
#include "le/match/matching_engine.hpp"

namespace {
using namespace le;

constexpr std::size_t kSymbols = 2;

void require(bool ok) {
    if (!ok) std::abort();
}

struct Reader {
    const std::uint8_t* p;
    std::size_t left;
    std::uint8_t u8() { return left ? (--left, *p++) : std::uint8_t{0}; }
    std::uint32_t u16() {
        const std::uint32_t hi = u8();
        return hi << 8 | u8();
    }
    std::uint32_t u32() {
        const std::uint32_t hi = u16();
        return hi << 16 | u16();
    }
};

Price read_price(Reader& in) {
    switch (in.u8() % 8) {
        case 0: return static_cast<Price>(in.u32());                            // anything
        case 1: return static_cast<Price>(in.u32() % 20'000'001) * kPennyTick;  // any valid
        case 2: return static_cast<Price>(in.u16()) * kPennyTick;               // several windows
        default: return 1'000'000 + static_cast<Price>(in.u8() % 16) * kPennyTick;  // crossing
    }
}

Command read_command(Reader& in, const std::vector<OrderId>& ids) {
    Command c;
    const std::uint8_t op = in.u8(), who = in.u8();
    c.type = op % 16 < 9 ? CmdType::New : op % 16 < 12 ? CmdType::Cancel : CmdType::Replace;
    if (op == 255) c.type = static_cast<CmdType>(in.u8());
    c.owner = who % 4;  // 0 is the market operator
    if (op % 16 == 15 && c.owner == kOperator)
        c.type = op & 16 ? CmdType::StartAuction : CmdType::Uncross;
    c.side = who & 4 ? Side::Sell : Side::Buy;
    c.symbol = who >> 3 & 1;
    if (who == 255) c.symbol = kSymbols, c.side = static_cast<Side>(in.u8());
    if (c.type == CmdType::New) {
        c.ord = static_cast<OrdType>(op >> 4 & 7);
        if (c.ord > OrdType::Market && op < 240) c.ord = OrdType::Limit;
    } else {
        // Any id ever issued (often stale), or now and then a made-up one.
        const std::uint32_t k = in.u16();
        c.order_id = ids.empty() || k == 0xFFFF ? OrderId{in.u32()} << 32 | in.u16()
                                                : ids[ids.size() - 1 - k % ids.size()];
    }
    if (c.type != CmdType::Cancel) {
        c.price = read_price(in);
        const std::uint8_t q = in.u8();
        c.qty = q < 250 ? q : in.u32();
        if (c.type == CmdType::New && op & 128) c.display = in.u8();
    }
    return c;
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Reader in{data, size};
    const std::uint8_t cap = in.u8();
    const std::uint32_t capacity = cap < 64 ? 1U + cap % 8 : 1024;  // sometimes nearly no room
    MatchingEngine fast(kSymbols, capacity), twin(kSymbols, capacity);
    ReferenceEngine slow(kSymbols);
    std::unordered_map<OrderId, OrderId> to_slow;  // the engines number orders differently
    std::vector<OrderId> ids;
    std::vector<Event> fe, se;

    for (std::uint64_t step = 1; in.left > 0; ++step) {
        Command c = read_command(in, ids);
        c.token = c.ts = step;
        fe.clear();
        se.clear();
        fast.process(c, [&](const Event& e) { fe.push_back(e); });
        twin.process(c, [](const Event&) {});
        require(!fe.empty());
        if (fe[0].reason == Reason::BookFull) {  // the reference has no size limit: skip it
            require(fe.size() == 1 && fast.pool().live() == capacity);
            continue;
        }
        const auto known = to_slow.find(c.order_id);
        Command sc = c;
        sc.order_id = known == to_slow.end() ? 0 : known->second;
        slow.process(sc, [&](const Event& e) { se.push_back(e); });
        require(fe.size() == se.size());
        for (std::size_t i = 0; i < fe.size(); ++i) {
            Event e = fe[i];
            if (e.type == EventType::Rejected) {
                require(e.order_id == c.order_id);
                e.order_id = sc.order_id;
            } else {
                if (e.type == EventType::Accepted || e.type == EventType::Replaced ||
                    e.type == EventType::Replenished) {
                    const bool acc = e.type == EventType::Accepted;
                    const OrderId id = acc ? e.order_id : e.other_id;
                    require(to_slow.emplace(id, acc ? se[i].order_id : se[i].other_id).second);
                    ids.push_back(id);
                }
                if (e.order_id) e.order_id = to_slow.at(e.order_id);
                if (e.other_id) e.other_id = to_slow.at(e.other_id);
            }
            require(std::memcmp(&e, &se[i], sizeof e) == 0);
        }
        require(fast.pool().live() == slow.live());
        for (SymbolId s = 0; s < kSymbols; ++s) {
            const Bbo b = fast.book(s).bbo();
            require(b == slow.bbo(s));
            require(fast.in_auction(s) == slow.in_auction(s));
            require(fast.in_auction(s) || !b.two_sided() || b.bid < b.ask);  // not crossed
        }
        if (step % 16 == 0 || in.left == 0)
            for (SymbolId s = 0; s < kSymbols; ++s)
                for (const auto& side : fast.book(s).sides)
                    require(side.check_invariants(fast.pool()));
    }
    require(fast.state_hash() == twin.state_hash());  // same commands, same book
    return 0;
}

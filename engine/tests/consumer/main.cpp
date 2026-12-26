// Reads a made-up day the way an outside project would.
#include <cstdio>

#include "le/book/market_book.hpp"
#include "le/demo/replay.hpp"

int main() {
    const auto day = le::demo::make_day(1, 1);
    le::MarketBook book(1U << 16);
    unsigned long messages = 0;
    for (std::size_t at = 0; at + 2 <= day.size(); ++messages) {
        const std::size_t len = le::itch::load_be<std::uint16_t>(&day[at]);
        if (book.apply(&day[at + 2], len) != le::itch::ParseResult::Ok) return 1;
        at += 2 + len;
    }
    std::printf("%lu messages\n", messages);
    return messages > 1000 && book.stats().unknown_order == 0 ? 0 : 1;
}

// Runs a length-prefixed ITCH 5.0 file (Nasdaq's sample files, unzipped, or the
// output of le_itch_gen) through MarketBook as fast as possible.
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "app.hpp"
#include "le/book/market_book.hpp"
#include "le/common/clock.hpp"
#include "le/net/socket.hpp"

namespace {
using app::ull;

// Walks the file message by message and never reads past its end.
struct Cursor {
    const std::uint8_t* at;
    const std::uint8_t* end;
    LE_INLINE bool next(const std::uint8_t*& msg, std::size_t& len) noexcept {
        if (end - at < 2) return false;
        len = le::itch::load_be<std::uint16_t>(at);
        if (static_cast<std::size_t>(end - at) < 2 + len) return false;
        msg = at + 2;
        at += 2 + len;
        return true;
    }
};

struct Counts {
    std::uint64_t messages = 0, bad = 0, by_type[256] = {};
};

// While message i is applied, memory for later messages is already on its way
// from RAM: first the hash slot (lookahead messages early), then the order it
// points to (half as early, once the slot has arrived). The book of a full trading day does not fit in any cache, so
// waiting for memory is most of the cost.
template <bool Prefetch>
Counts replay(Cursor in, unsigned lookahead, le::MarketBook& book) {
    Counts c;
    Cursor far = in, near = in;
    const std::uint8_t* m = nullptr;
    std::size_t len = 0;
    if constexpr (Prefetch) {
        for (unsigned i = 0; i < lookahead && far.next(m, len); ++i) book.prefetch_far(m, len);
        for (unsigned i = 0; i < lookahead / 2 && near.next(m, len); ++i) book.prefetch_near(m, len);
    }
    while (in.next(m, len)) {
        if constexpr (Prefetch) {
            const std::uint8_t* am = nullptr;
            std::size_t alen = 0;
            if (far.next(am, alen)) book.prefetch_far(am, alen);
            if (near.next(am, alen)) book.prefetch_near(am, alen);
        }
        ++c.messages;
        if (LE_UNLIKELY(book.apply(m, len) != le::itch::ParseResult::Ok)) ++c.bad;
        else ++c.by_type[m[0]];
    }
    return c;
}

void print_book(const le::Book& b, const std::string& name) {
    std::printf("\n%s, best 5 levels\n%12s %10s | %-10s %s\n", name.c_str(), "bid shares", "bid",
                "ask", "ask shares");
    struct Row {
        double price = 0;
        std::uint64_t qty = 0;
    } rows[2][5];
    for (const le::Side side : {le::Side::Buy, le::Side::Sell}) {
        int n = 0;
        b.side(side).for_each([&](std::int32_t key, const le::Level& l) {
            rows[le::index_of(side)][n] = {le::key_to_price(side, key) / 10'000.0, l.qty};
            return ++n < 5;
        });
    }
    for (int i = 0; i < 5; ++i)
        std::printf("%12llu %10.4f | %-10.4f %llu\n", ull(rows[0][i].qty), rows[0][i].price,
                    rows[1][i].price, ull(rows[1][i].qty));
}
}  // namespace

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Replays an ITCH file and measures book building speed.");
        const std::string path = args.str("file", "", "length-prefixed ITCH 5.0 file, not compressed");
        const auto prefetch = args.num("prefetch", 8U, "messages to look ahead (0 = no prefetching)");
        const auto max_orders = args.num("max-orders", 1U << 22, "room for resting orders");
        const std::string symbol = args.str("symbol", "", "print the final book of this ticker");
        args.done();
        if (path.empty()) args.fail("--file is required (le_itch_gen can make one)");

        const le::net::Fd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
        struct stat st {};
        if (!fd || fstat(fd.get(), &st) != 0) le::net::throw_errno("cannot open " + path);
        const auto size = static_cast<std::size_t>(st.st_size);
        if (size == 0) args.fail(path + " is empty");
        // Small files are loaded up front, so that we time the book and not the
        // disk. A full trading day (10+ GB) is read while we go.
        const int populate = size < (1ULL << 30) ? MAP_POPULATE : 0;
        void* p = mmap(nullptr, size, PROT_READ, MAP_PRIVATE | populate, fd.get(), 0);
        if (p == MAP_FAILED) le::net::throw_errno("mmap " + path);
        madvise(p, size, MADV_SEQUENTIAL);
        const auto* bytes = static_cast<const std::uint8_t*>(p);

        le::MarketBook book(max_orders);
        const Cursor all{bytes, bytes + size};
        const std::uint64_t t0 = le::mono_ns();
        const Counts c = prefetch ? replay<true>(all, prefetch, book) : replay<false>(all, 0, book);
        const double s = static_cast<double>(le::mono_ns() - t0) / 1e9;

        // Walk the lengths once more to see whether the file ends cleanly.
        Cursor check = all;
        const std::uint8_t* m = nullptr;
        std::size_t len = 0;
        while (check.next(m, len)) {}
        if (check.at != check.end)
            std::printf("warning: file is cut off, last %td bytes ignored\n", check.end - check.at);

        const auto& b = book.stats();
        std::printf("%llu messages in %.3f s = %.2f M/s (%.1f ns each), prefetch %u\n",
                    ull(c.messages), s, static_cast<double>(c.messages) / s / 1e6,
                    s * 1e9 / static_cast<double>(std::max<std::uint64_t>(c.messages, 1)), prefetch);
        std::printf("by type:");
        for (int t = 0; t < 256; ++t)
            if (c.by_type[t]) std::printf(" %c=%llu", t, ull(c.by_type[t]));
        std::printf("\nunreadable %llu, unknown order %llu, inconsistent %llu, resting at end %u\n",
                    ull(c.bad), ull(b.unknown_order), ull(b.inconsistent), book.pool().live());
        if (b.capacity_drops)
            std::printf("WARNING: %llu adds did not fit, books are WRONG; raise --max-orders\n",
                        ull(b.capacity_drops));
        if (!symbol.empty()) {
            const le::SymbolId id = symbol.size() <= 8 ? book.find_symbol(symbol.c_str()) : le::SymbolId{0};
            if (id == 0 || !book.book(id)) std::printf("\nno orders seen for '%s'\n", symbol.c_str());
            else print_book(*book.book(id), symbol);
        }
        munmap(p, size);
        return 0;
    });
}

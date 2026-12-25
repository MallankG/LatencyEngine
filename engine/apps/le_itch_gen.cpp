// Writes a made-up ITCH 5.0 file: random orders go through the real matching
// engine, so the messages are consistent, like those of a real trading day.
// File format as Nasdaq publishes it: 2-byte big-endian length, then the message.
#include <cstring>
#include <memory>

#include "app.hpp"
#include "le/baseline/order_flow.hpp"
#include "le/exchange/itch_encode.hpp"
#include "le/match/matching_engine.hpp"

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Generates a synthetic ITCH file for le_itch_replay.");
        const std::string path = args.str("out", "synthetic.itch", "file to write (overwritten)");
        const auto messages = args.num("messages", std::uint64_t{5'000'000}, "messages to write");
        const auto symbols = args.num("symbols", 100U, "number of stocks");
        const auto live = args.num("live", 200'000U, "orders resting at the same time, roughly");
        const auto seed = args.num("seed", std::uint64_t{1}, "same seed = same file");
        args.done();
        if (symbols == 0 || symbols > 65'534) args.fail("--symbols must be 1 to 65534");
        if (live == 0 || live > 50'000'000) args.fail("--live must be 1 to 50000000");

        const std::unique_ptr<std::FILE, int (*)(std::FILE*)> out(std::fopen(path.c_str(), "wb"),
                                                                  &std::fclose);
        if (!out) args.fail("cannot write " + path);
        std::vector<le::Stock8> names;
        for (const auto& s : app::make_symbols(symbols)) names.push_back(le::pad_ticker(s));

        std::uint64_t written = 0, bytes = 0;
        bool ok = true;
        std::uint8_t buf[2 + le::itch::kMaxMessage];
        const auto write = [&](std::size_t len) {
            if (len == 0 || written == messages) return;
            le::itch::store_be<std::uint16_t>(buf, static_cast<std::uint16_t>(len));
            ok &= std::fwrite(buf, 1, len + 2, out.get()) == len + 2;
            ++written;
            bytes += len + 2;
        };
        write(le::itch::encode_system(buf + 2, 'O', 0));
        for (unsigned s = 0; s < symbols; ++s)
            write(le::itch::encode_directory(buf + 2, le::locate_of(static_cast<le::SymbolId>(s)),
                                             names[s].data(), 0));

        le::OrderFlow flow({.seed = seed, .symbols = symbols, .target_live = live});
        le::MatchingEngine engine(symbols, live * 2 + 1000);
        std::uint64_t match_no = 0;
        while (written < messages && ok)
            engine.process(flow.next(), [&](const le::Event& e) {
                flow.observe(e);
                le::encode_event(e, names, match_no, [&](const std::uint8_t* m, std::size_t len) {
                    std::memcpy(buf + 2, m, len);
                    write(len);
                });
            });
        if (!ok || std::fflush(out.get()) != 0) args.fail("write error on " + path + " (disk full?)");
        std::printf("%s: %llu messages, %.1f MB, %llu trades\n", path.c_str(), app::ull(written),
                    static_cast<double>(bytes) / 1e6, app::ull(match_no));
        return 0;
    });
}

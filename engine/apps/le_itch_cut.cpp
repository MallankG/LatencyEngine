// Cuts a few stocks out of a Nasdaq day file, for the replay page in frontend/:
//
//   gunzip -c 12302019.NASDAQ_ITCH50.gz | le_itch_cut --stocks=AAPL,MSFT --out=small.itch
#include <fstream>
#include <sstream>

#include "app.hpp"
#include "le/itch/cut.hpp"

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Copies a few stocks out of an ITCH 5.0 file.");
        const auto file =
            args.str("file", "/dev/stdin", "length-prefixed ITCH 5.0 file, not compressed");
        const auto path = args.str("out", "small.itch", "file to write (overwritten)");
        const auto list = args.str("stocks", "AAPL", "comma separated tickers");
        const double hour =
            args.num("until", 10.0, "stop at this hour, New York time; 9.75 = 9:45");
        args.done();
        std::vector<std::string> stocks;
        std::stringstream names(list);
        for (std::string s; std::getline(names, s, ',');) stocks.push_back(s);
        std::ifstream in(file, std::ios::binary);
        if (!in) throw std::runtime_error("cannot open " + file);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) throw std::runtime_error("cannot write " + path);
        const auto r = le::itch::cut(in, out, stocks, static_cast<std::uint64_t>(hour * 3600e9));
        if (r.found.size() != stocks.size())
            std::fprintf(stderr, "warning: only %zu of %zu stocks found\n", r.found.size(),
                         stocks.size());
        std::printf("%s: %llu of %llu messages, %.1f MB\n", path.c_str(), app::ull(r.kept),
                    app::ull(r.read), static_cast<double>(r.bytes) / 1e6);
        return 0;
    });
}

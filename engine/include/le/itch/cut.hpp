#pragma once
// Copies a few stocks out of a day file, so that it gets small enough for a
// browser. Reads from a stream, so a compressed file can be piped in and
// reading stops as soon as `until` is reached.
#include <algorithm>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "le/itch/codec.hpp"

namespace le::itch {

struct CutResult {
    std::uint64_t read = 0, kept = 0, bytes = 0;
    std::vector<std::string> found;
};

inline CutResult cut(std::istream& in, std::ostream& out, const std::vector<std::string>& stocks,
                     std::uint64_t until_ns) {
    CutResult r;
    std::vector<bool> wanted(65'536, false);
    std::uint8_t b[2 + kMaxMessage];
    while (in.read(reinterpret_cast<char*>(b), 2)) {
        const std::size_t len = load_be<std::uint16_t>(b);
        std::uint8_t* m = b + 2;
        if (len == 0 || len > kMaxMessage) throw std::runtime_error("not an ITCH 5.0 file");
        if (!in.read(reinterpret_cast<char*>(m), static_cast<std::streamsize>(len))) break;
        if (message_size(m[0]) != len) throw std::runtime_error("not an ITCH 5.0 file");
        ++r.read;
        if (load_be48(m + 5) > until_ns) break;
        const auto locate = load_be<std::uint16_t>(m + 1);
        if (m[0] == 'R') {
            std::string name(reinterpret_cast<const char*>(m + 11), 8);
            name.erase(name.find_last_not_of(' ') + 1);
            if (std::find(stocks.begin(), stocks.end(), name) != stocks.end()) {
                wanted[locate] = true;
                r.found.push_back(name);
            }
        }
        // Everything about these stocks, from the first message of the day on: a
        // book is only right if no earlier order is missing.
        if (m[0] != 'S' && !wanted[locate]) continue;
        out.write(reinterpret_cast<const char*>(b), static_cast<std::streamsize>(2 + len));
        ++r.kept;
        r.bytes += 2 + len;
    }
    if (!out) throw std::runtime_error("cannot write the output");
    return r;
}

}  // namespace le::itch

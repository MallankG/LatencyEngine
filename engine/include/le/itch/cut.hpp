#pragma once
// Copies a few stocks out of a day file, so that it gets small enough for a
// browser. Takes the file in pieces of any size, so nobody has to hold all of
// it, and says when to stop reading.
#include <algorithm>
#include <cstring>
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

class Cutter {
public:
    Cutter(std::vector<std::string> stocks, std::uint64_t until_ns)
        : stocks_(std::move(stocks)), until_(until_ns) {}

    // Calls keep(bytes, size) for every piece to keep. False: `until` is
    // reached, so the rest of the file is not needed.
    template <class Keep>
    bool push(const std::uint8_t* p, std::size_t n, Keep&& keep) {
        // Finish the message that the last piece broke off.
        while (have_ > 0 && n > 0 && !done_) {
            const std::size_t want = have_ < 2 ? 2 : 2 + size_of(part_);
            const std::size_t take = std::min(want - have_, n);
            std::memcpy(part_ + have_, p, take);
            have_ += take, p += take, n -= take;
            if (have_ >= 2 && have_ == 2 + size_of(part_)) {
                message(part_, have_, keep);
                have_ = 0;
            }
        }
        while (n >= 2 && !done_) {
            const std::size_t size = 2 + size_of(p);
            if (n < size) break;
            message(p, size, keep);
            p += size, n -= size;
        }
        if (n > 0 && !done_) {
            std::memcpy(part_, p, n);
            have_ = n;
        }
        return !done_;
    }

    const CutResult& result() const { return r_; }
    std::uint64_t now() const { return now_; }  // time of the last message read

private:
    static std::size_t size_of(const std::uint8_t* b) {
        const std::size_t len = load_be<std::uint16_t>(b);
        if (len == 0 || len > kMaxMessage) throw std::runtime_error("not an ITCH 5.0 file");
        return len;
    }

    template <class Keep>
    void message(const std::uint8_t* b, std::size_t size, Keep&& keep) {
        const std::uint8_t* m = b + 2;
        if (message_size(m[0]) != size - 2) throw std::runtime_error("not an ITCH 5.0 file");
        ++r_.read;
        now_ = load_be48(m + 5);
        if (now_ > until_) {
            done_ = true;
            return;
        }
        const auto locate = load_be<std::uint16_t>(m + 1);
        if (m[0] == 'R') {
            std::string name(reinterpret_cast<const char*>(m + 11), 8);
            name.erase(name.find_last_not_of(' ') + 1);
            if (std::find(stocks_.begin(), stocks_.end(), name) != stocks_.end()) {
                wanted_[locate] = true;
                r_.found.push_back(name);
            }
        }
        // Everything about these stocks, from the first message of the day on: a
        // book is only right if no earlier order is missing.
        if (m[0] != 'S' && !wanted_[locate]) return;
        keep(b, size);
        ++r_.kept;
        r_.bytes += size;
    }

    std::vector<std::string> stocks_;
    std::uint64_t until_, now_ = 0;
    std::vector<bool> wanted_ = std::vector<bool>(65'536, false);
    std::uint8_t part_[2 + kMaxMessage] = {};
    std::size_t have_ = 0;
    bool done_ = false;
    CutResult r_;
};

inline CutResult cut(std::istream& in, std::ostream& out, const std::vector<std::string>& stocks,
                     std::uint64_t until_ns) {
    Cutter c(stocks, until_ns);
    std::vector<char> piece(1 << 16);
    const auto keep = [&](const std::uint8_t* b, std::size_t n) {
        out.write(reinterpret_cast<const char*>(b), static_cast<std::streamsize>(n));
    };
    bool more = true;
    while (more && (in.read(piece.data(), static_cast<std::streamsize>(piece.size())), in.gcount() > 0))
        more = c.push(reinterpret_cast<const std::uint8_t*>(piece.data()),
                      static_cast<std::size_t>(in.gcount()), keep);
    if (!out) throw std::runtime_error("cannot write the output");
    return c.result();
}

}  // namespace le::itch

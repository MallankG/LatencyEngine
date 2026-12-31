#pragma once
// Asks for lost market data. With a cluster every copy can answer, so there may be
// several addresses. One is enough as long as it answers. If nothing has moved since
// the last question, the next one is asked: that machine may be dead.
#include <vector>

#include "le/net/mold_udp.hpp"
#include "le/net/socket.hpp"

namespace le::net {

class GapRequests {
public:
    GapRequests() = default;
    explicit GapRequests(const std::vector<Endpoint>& sources) {
        for (const Endpoint& e : sources) {
            const Fd& fd = sockets_.emplace_back(udp_sender(e));
            hint_option(fd, SOL_SOCKET, SO_RCVBUF, 8 << 20);
            hint_option(fd, SOL_SOCKET, SO_RCVBUFFORCE, 8 << 20);
        }
    }
    explicit operator bool() const noexcept { return !sockets_.empty(); }

    // Sends the requests that are due now. Returns how many.
    std::uint64_t ask(MoldReceiver& rx, std::uint64_t now, std::uint64_t timeout) {
        std::uint8_t request[kMoldHeader];
        std::uint64_t n = 0;
        for (; rx.make_request(request, now, timeout); ++n) {
            const std::uint64_t first = read_mold_header(request).sequence;
            if (first <= last_asked_) next_ = (next_ + 1) % sockets_.size();
            last_asked_ = first;
            udp_send(sockets_[next_], request, sizeof request);
        }
        return n;
    }
    // For reading the answers.
    const std::vector<Fd>& sockets() const noexcept { return sockets_; }

private:
    std::vector<Fd> sockets_;
    std::size_t next_ = 0;
    std::uint64_t last_asked_ = 0;
};

}  // namespace le::net

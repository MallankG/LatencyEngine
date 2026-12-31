#pragma once
// For tests: ports that nobody uses at the moment. A program that is killed and started
// again must find its old port, so the port cannot be "0 = any".
#include <random>
#include <vector>

#include "le/net/socket.hpp"

namespace le::net {

// `type`: SOCK_STREAM or SOCK_DGRAM. The kernel gives every other socket a number from
// 32768 up. We stay below, or somebody would soon be given one of ours.
inline std::vector<Endpoint> free_ports(std::size_t n, int type) {
    std::random_device random;
    std::vector<Fd> hold;  // until all are found, so that no port comes twice
    std::vector<Endpoint> found;
    for (int tries = 0; found.size() < n; ++tries) {
        if (tries > 1000) throw std::runtime_error("no free ports");
        const Endpoint e{"127.0.0.1", static_cast<std::uint16_t>(10'000 + random() % 20'000)};
        Fd fd = make_socket(type);
        const sockaddr_in a = to_sockaddr(e);
        if (::bind(fd.get(), as_sockaddr(a), sizeof a) != 0) continue;
        hold.push_back(std::move(fd));
        found.push_back(e);
    }
    return found;
}

}  // namespace le::net

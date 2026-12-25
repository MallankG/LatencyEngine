#pragma once
// Thin helpers over Linux sockets. Two rules:
//   * setup errors throw (nothing can run without the socket),
//   * send/receive on the hot path never throw, they return a small result.
// Every socket is non-blocking: a hot loop must never go to sleep in the kernel.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "le/common/platform.hpp"

namespace le::net {

// Owns one file descriptor and closes it exactly once.
class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) noexcept : fd_(fd) {}
    ~Fd() { reset(); }
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        std::swap(fd_, o.fd_);
        return *this;
    }
    void reset() noexcept {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }
    int get() const noexcept { return fd_; }
    explicit operator bool() const noexcept { return fd_ >= 0; }

private:
    int fd_ = -1;
};

struct Endpoint {
    std::string ip = "127.0.0.1";
    std::uint16_t port = 0;  // 0 = let the kernel pick a free one (tests)
};

inline Endpoint parse_endpoint(std::string_view s) {  // "239.1.1.1:5000"
    const auto colon = s.rfind(':');
    unsigned port = 0;
    if (colon != std::string_view::npos) {
        const char* end = s.data() + s.size();
        const auto r = std::from_chars(s.data() + colon + 1, end, port);
        if (r.ec == std::errc{} && r.ptr == end && port <= 65535)
            return {std::string(s.substr(0, colon)), static_cast<std::uint16_t>(port)};
    }
    throw std::invalid_argument("expected ip:port, got '" + std::string(s) + "'");
}

[[noreturn]] inline void throw_errno(const std::string& what) {
    throw std::system_error(errno, std::generic_category(), what);
}

inline sockaddr_in to_sockaddr(const Endpoint& e) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(e.port);
    if (inet_pton(AF_INET, e.ip.c_str(), &a.sin_addr) != 1)
        throw std::invalid_argument("bad IPv4 address '" + e.ip + "'");
    return a;
}
inline const sockaddr* as_sockaddr(const sockaddr_in& a) noexcept {
    return reinterpret_cast<const sockaddr*>(&a);
}
inline bool is_multicast(const sockaddr_in& a) noexcept {
    return (ntohl(a.sin_addr.s_addr) >> 28) == 0xE;  // 224.0.0.0 - 239.255.255.255
}

inline std::uint16_t local_port(const Fd& fd) {
    sockaddr_in a{};
    socklen_t len = sizeof a;
    if (getsockname(fd.get(), reinterpret_cast<sockaddr*>(&a), &len) != 0)
        throw_errno("getsockname");
    return ntohs(a.sin_port);
}

inline Fd make_socket(int type) {
    Fd fd(::socket(AF_INET, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!fd) throw_errno("socket");
    return fd;
}
inline void set_option(const Fd& fd, int level, int name, int value, const char* what) {
    if (setsockopt(fd.get(), level, name, &value, sizeof value) != 0) throw_errno(what);
}
// Performance hints: worth asking for, fine to be refused.
inline void hint_option(const Fd& fd, int level, int name, int value) noexcept {
    (void)setsockopt(fd.get(), level, name, &value, sizeof value);
}
// Poll the network card for up to 50 us inside recv() instead of waiting for an
// interrupt. Does nothing on loopback; usually needs CAP_NET_ADMIN.
inline void hint_busy_poll(const Fd& fd) noexcept { hint_option(fd, SOL_SOCKET, SO_BUSY_POLL, 50); }

// Nagle's algorithm holds small writes back hoping to merge them. Orders are
// small writes, so it must be off.
inline void set_nodelay(const Fd& fd) { set_option(fd, IPPROTO_TCP, TCP_NODELAY, 1, "TCP_NODELAY"); }

// A peer that loses power or its cable never says goodbye, and TCP alone would
// wait for it for hours. Probe after 5 quiet seconds, give up 3 seconds later.
// USER_TIMEOUT is the same limit for data that was sent but never confirmed.
inline void detect_dead_peer(const Fd& fd) noexcept {
    hint_option(fd, SOL_SOCKET, SO_KEEPALIVE, 1);
    hint_option(fd, IPPROTO_TCP, TCP_KEEPIDLE, 5);
    hint_option(fd, IPPROTO_TCP, TCP_KEEPINTVL, 1);
    hint_option(fd, IPPROTO_TCP, TCP_KEEPCNT, 3);
    hint_option(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, 8000);  // milliseconds
}

inline Fd tcp_listen(const Endpoint& e) {
    Fd fd = make_socket(SOCK_STREAM);
    set_option(fd, SOL_SOCKET, SO_REUSEADDR, 1, "SO_REUSEADDR");
    const sockaddr_in a = to_sockaddr(e);
    if (::bind(fd.get(), as_sockaddr(a), sizeof a) != 0)
        throw_errno("bind tcp " + e.ip + ":" + std::to_string(e.port));
    if (::listen(fd.get(), 64) != 0) throw_errno("listen");
    return fd;
}

inline Fd tcp_connect(const Endpoint& e, int timeout_ms = 2000) {
    Fd fd = make_socket(SOCK_STREAM);
    set_nodelay(fd);
    hint_busy_poll(fd);
    const sockaddr_in a = to_sockaddr(e);
    if (::connect(fd.get(), as_sockaddr(a), sizeof a) != 0) {
        if (errno != EINPROGRESS) throw_errno("connect " + e.ip + ":" + std::to_string(e.port));
        pollfd p{fd.get(), POLLOUT, 0};
        const int n = ::poll(&p, 1, timeout_ms);
        int err = n == 0 ? ETIMEDOUT : 0;
        socklen_t len = sizeof err;
        if (n > 0) getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &err, &len);
        if (n < 0) err = errno;
        if (err != 0) {
            errno = err;
            throw_errno("connect " + e.ip + ":" + std::to_string(e.port));
        }
    }
    return fd;
}

// UDP socket that always sends to `to`. connect() on UDP sends nothing: it
// stores the destination so the kernel skips a route lookup on every packet.
inline Fd udp_sender(const Endpoint& to, const std::string& interface_ip = "127.0.0.1") {
    Fd fd = make_socket(SOCK_DGRAM);
    hint_option(fd, SOL_SOCKET, SO_SNDBUF, 4 << 20);
    const sockaddr_in a = to_sockaddr(to);
    if (is_multicast(a)) {
        const in_addr nic = to_sockaddr({interface_ip, 0}).sin_addr;
        if (setsockopt(fd.get(), IPPROTO_IP, IP_MULTICAST_IF, &nic, sizeof nic) != 0)
            throw_errno("IP_MULTICAST_IF");
        set_option(fd, IPPROTO_IP, IP_MULTICAST_LOOP, 1, "IP_MULTICAST_LOOP");
    }
    if (::connect(fd.get(), as_sockaddr(a), sizeof a) != 0) throw_errno("connect udp");
    return fd;
}

// Multicast address: join the group. Any other address: plain bind.
inline Fd udp_receiver(const Endpoint& at, const std::string& interface_ip = "127.0.0.1") {
    Fd fd = make_socket(SOCK_DGRAM);
    const sockaddr_in a = to_sockaddr(at);
    if (is_multicast(a)) set_option(fd, SOL_SOCKET, SO_REUSEADDR, 1, "SO_REUSEADDR");
    // A big kernel buffer absorbs bursts while we are busy. FORCE ignores the
    // system limit but needs root, so try it after the polite version.
    hint_option(fd, SOL_SOCKET, SO_RCVBUF, 8 << 20);
    hint_option(fd, SOL_SOCKET, SO_RCVBUFFORCE, 8 << 20);
    hint_busy_poll(fd);
    // Bind to the group address itself, not 0.0.0.0. Otherwise Linux also hands
    // us packets of every other group on this port that anyone here has joined.
    if (::bind(fd.get(), as_sockaddr(a), sizeof a) != 0)
        throw_errno("bind udp " + at.ip + ":" + std::to_string(at.port));
    if (is_multicast(a)) {
        ip_mreq m{};
        m.imr_multiaddr = a.sin_addr;
        m.imr_interface = to_sockaddr({interface_ip, 0}).sin_addr;
        if (setsockopt(fd.get(), IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m) != 0)
            throw_errno("IP_ADD_MEMBERSHIP " + at.ip);
    }
    return fd;
}

// Best effort: UDP may lose packets anyway and the receiver repairs gaps.
LE_INLINE void udp_send(const Fd& fd, const std::uint8_t* p, std::size_t n) noexcept {
    // "Connection refused" is about an EARLIER packet nobody was listening for,
    // and reporting it costs us this one. So try exactly once more.
    if (::send(fd.get(), p, n, MSG_NOSIGNAL) < 0 && errno == ECONNREFUSED)
        (void)::send(fd.get(), p, n, MSG_NOSIGNAL);
}
// Bytes received, 0 when nothing is waiting.
LE_INLINE std::size_t udp_recv(const Fd& fd, std::uint8_t* p, std::size_t cap) noexcept {
    const ssize_t n = ::recv(fd.get(), p, cap, 0);
    return n > 0 ? static_cast<std::size_t>(n) : 0;
}

// Fixed-capacity byte queue between a TCP stream and message-sized code.
class ByteBuffer {
public:
    explicit ByteBuffer(std::size_t capacity) : bytes_(capacity) {}

    const std::uint8_t* data() const noexcept { return bytes_.data() + head_; }
    std::size_t size() const noexcept { return tail_ - head_; }
    std::size_t room() const noexcept { return bytes_.size() - size(); }
    void clear() noexcept { head_ = tail_ = 0; }
    void consume(std::size_t n) noexcept {
        head_ += n;
        if (head_ == tail_) clear();
    }
    bool append(const void* p, std::size_t n) noexcept {
        if (LE_UNLIKELY(n > room())) return false;
        if (LE_UNLIKELY(bytes_.size() - tail_ < n)) compact();
        std::memcpy(bytes_.data() + tail_, p, n);
        tail_ += n;
        return true;
    }

    // TCP -> buffer. False when the connection is closed or broken.
    // `got` = bytes read; 0 with a true result means "nothing right now".
    bool fill_from(const Fd& fd, std::size_t& got) noexcept {
        got = 0;
        if (tail_ == bytes_.size()) compact();
        if (tail_ == bytes_.size()) return true;  // full: not an error, try later
        const ssize_t n = ::recv(fd.get(), bytes_.data() + tail_, bytes_.size() - tail_, 0);
        if (n > 0) {
            got = static_cast<std::size_t>(n);
            tail_ += got;
            return true;
        }
        return n < 0 && (errno == EAGAIN || errno == EINTR);
    }
    // Buffer -> TCP, as much as the kernel takes. False when broken.
    bool drain_to(const Fd& fd) noexcept {
        while (size() != 0) {
            const ssize_t n = ::send(fd.get(), data(), size(), MSG_NOSIGNAL);
            if (n < 0) return errno == EAGAIN || errno == EINTR;
            consume(static_cast<std::size_t>(n));
        }
        return true;
    }

private:
    void compact() noexcept {
        std::memmove(bytes_.data(), bytes_.data() + head_, size());
        tail_ -= head_;
        head_ = 0;
    }
    std::vector<std::uint8_t> bytes_;
    std::size_t head_ = 0, tail_ = 0;
};

}  // namespace le::net

#pragma once
// A private toy network for the XDP test and benchmark:
//
//   [sender namespace]  le_tx 10.77.0.1 ====veth cable==== le_rx 10.77.0.2  [receiver namespace]
//
// A network namespace is a separate copy of the network: own cards, addresses,
// ports. Ours have no name, so the kernel deletes them, and the cards in them,
// when the last thread or descriptor using them is gone. A crash can not leave
// anything behind, and the machine's real cards are never visible from inside.
#include <fcntl.h>
#include <linux/if_link.h>
#include <linux/rtnetlink.h>
#include <linux/veth.h>
#include <net/if.h>
#include <sched.h>
#include <sys/ioctl.h>

#include "le/common/clock.hpp"
#include "le/net/socket.hpp"

namespace le::net {

class VethLab {
public:
    static constexpr const char *kRx = "le_rx", *kTx = "le_tx";
    static constexpr const char *kRxIp = "10.77.0.2", *kTxIp = "10.77.0.1";

    // Moves the CALLING THREAD into the receiver namespace, for good. Throws
    // std::system_error (EPERM) without root.
    VethLab() {
        rx_ns_ = new_namespace();
        tx_ns_ = new_namespace();
        create_pair();
        bring_up(kTx, kTxIp);
        enter(rx_ns_);
        bring_up(kRx, kRxIp);
        // The cable reports "connected" a moment after both ends are up. Mostly
        // milliseconds, but the kernel may put it off for a full second.
        const std::uint64_t end = mono_ns() + 5'000'000'000;
        while (!running(kRx)) {
            if (mono_ns() > end) throw std::runtime_error("veth pair does not come up");
            usleep(1000);
        }
    }
    void enter_sender() const { enter(tx_ns_); }  // calling thread only, like the constructor

private:
    static Fd new_namespace() {
        if (unshare(CLONE_NEWNET) != 0) throw_errno("new network namespace (needs root)");
        Fd fd(open("/proc/thread-self/ns/net", O_RDONLY | O_CLOEXEC));
        if (!fd) throw_errno("open network namespace");
        return fd;
    }
    static void enter(const Fd& ns) {
        if (setns(ns.get(), CLONE_NEWNET) != 0) throw_errno("setns");
    }

    static ifreq request_for(const char* name) {
        ifreq r{};
        std::memcpy(r.ifr_name, name, std::strlen(name));
        return r;
    }
    static void bring_up(const char* name, const char* ip) {
        const Fd fd = make_socket(SOCK_DGRAM);
        ifreq r = request_for(name);
        sockaddr_in a = to_sockaddr({ip, 0});
        std::memcpy(&r.ifr_addr, &a, sizeof a);
        if (ioctl(fd.get(), SIOCSIFADDR, &r) != 0) throw_errno("set address");
        a = to_sockaddr({"255.255.255.0", 0});
        std::memcpy(&r.ifr_netmask, &a, sizeof a);
        if (ioctl(fd.get(), SIOCSIFNETMASK, &r) != 0) throw_errno("set netmask");
        r = request_for(name);
        r.ifr_flags = IFF_UP;
        if (ioctl(fd.get(), SIOCSIFFLAGS, &r) != 0) throw_errno("set link up");
    }
    static bool running(const char* name) {
        const Fd fd = make_socket(SOCK_DGRAM);
        ifreq r = request_for(name);
        return ioctl(fd.get(), SIOCGIFFLAGS, &r) == 0 && (r.ifr_flags & IFF_RUNNING) != 0;
    }

    // There is no simple call to create a card. It takes a netlink message: a
    // list of nested (length, type, data) records. This is what
    // `ip link add le_tx type veth peer name le_rx netns <fd>` sends.
    void create_pair() const {
        std::vector<std::uint8_t> m;
        const auto put = [&](const void* p, std::size_t n) {
            const auto* b = static_cast<const std::uint8_t*>(p);
            m.insert(m.end(), b, b + n);
            m.resize((m.size() + 3) & ~std::size_t{3});  // records start at multiples of 4
        };
        const auto open_record = [&](std::uint16_t type) {
            const std::size_t at = m.size();
            const rtattr a{0, type};
            put(&a, sizeof a);
            return at;
        };
        const auto close_record = [&](std::size_t at) {  // now the length is known
            const auto len = static_cast<std::uint16_t>(m.size() - at);
            std::memcpy(&m[at], &len, sizeof len);
        };
        const auto record = [&](std::uint16_t type, const void* p, std::size_t n) {
            const rtattr a{static_cast<std::uint16_t>(sizeof(rtattr) + n), type};
            put(&a, sizeof a);
            put(p, n);
        };
        nlmsghdr h{};
        h.nlmsg_type = RTM_NEWLINK;
        h.nlmsg_flags = NLM_F_REQUEST | NLM_F_CREATE | NLM_F_EXCL | NLM_F_ACK;
        const ifinfomsg info{};
        const int peer_ns = rx_ns_.get();
        put(&h, sizeof h);
        put(&info, sizeof info);
        record(IFLA_IFNAME, kTx, std::strlen(kTx) + 1);
        const auto link_info = open_record(IFLA_LINKINFO);
        record(IFLA_INFO_KIND, "veth", 4);
        const auto data = open_record(IFLA_INFO_DATA);
        const auto peer = open_record(VETH_INFO_PEER);
        put(&info, sizeof info);
        record(IFLA_IFNAME, kRx, std::strlen(kRx) + 1);
        record(IFLA_NET_NS_FD, &peer_ns, sizeof peer_ns);
        close_record(peer);
        close_record(data);
        close_record(link_info);
        h.nlmsg_len = static_cast<std::uint32_t>(m.size());
        std::memcpy(m.data(), &h, sizeof h);

        const Fd fd(::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE));
        if (!fd) throw_errno("netlink socket");
        struct {
            nlmsghdr header;
            nlmsgerr result;
            char rest[512];
        } reply{};
        if (::send(fd.get(), m.data(), m.size(), 0) < 0 ||
            ::recv(fd.get(), &reply, sizeof reply, 0) < 0)
            throw_errno("netlink");
        if (reply.header.nlmsg_type == NLMSG_ERROR && reply.result.error != 0) {
            errno = -reply.result.error;
            throw_errno("create veth pair");
        }
    }

    Fd rx_ns_, tx_ns_;
};

}  // namespace le::net

#pragma once
// From a raw Ethernet frame to the UDP payload inside it. The kernel normally
// does this. With AF_XDP we get the bytes as they were on the wire.
//
//   Ethernet (14) | maybe a VLAN tag (4) | IPv4 (20-60) | UDP (8) | payload
//
// A pure function: no socket and no privileges, so tests can feed it anything.
#include <arpa/inet.h>

#include <cstring>

#include "le/itch/codec.hpp"

namespace le::net {

enum class FrameStatus : std::uint8_t {
    Ok,
    TooShort,     // the frame ends inside a header, or before the length IP promises
    NotIpv4,      // ARP, IPv6, two VLAN tags, ...
    BadIpHeader,  // impossible header length, or wrong checksum
    Fragment,     // only a piece of a datagram; putting it together is the kernel's job
    NotUdp,
    BadUdpLength,
};

struct UdpFrame {
    const std::uint8_t* payload = nullptr;  // points into the frame, nothing is copied
    std::size_t len = 0;
    std::uint32_t dst_ip = 0;  // host byte order, like dst_port
    std::uint16_t dst_port = 0;
};

inline constexpr std::size_t kEthHeader = 14, kVlanTag = 4, kIpv4Header = 20, kUdpHeader = 8;

// Sum of all 16-bit words, carries folded back in. 0xFFFF for an intact header.
LE_INLINE std::uint32_t ipv4_header_sum(const std::uint8_t* ip, std::size_t len) noexcept {
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < len; i += 2) sum += itch::load_be<std::uint16_t>(ip + i);
    sum = (sum & 0xFFFF) + (sum >> 16);
    return (sum & 0xFFFF) + (sum >> 16);
}

// Every length is checked before the bytes behind it are read. Lengths written
// inside the packet are claims by a stranger; only `len` is known to be true.
//
// The UDP checksum is NOT checked. A sender on the same machine (veth, loopback)
// leaves it unfinished because the "card" would complete it, and XDP sees the
// packet before anyone did. On a real wire the Ethernet checksum still protects us.
LE_INLINE FrameStatus parse_udp_frame(const std::uint8_t* p, std::size_t len,
                                      UdpFrame& out) noexcept {
    using itch::load_be;
    std::size_t at = kEthHeader;
    if (LE_UNLIKELY(len < at)) return FrameStatus::TooShort;
    std::uint16_t type = load_be<std::uint16_t>(p + 12);
    if (LE_UNLIKELY(type == 0x8100)) {  // VLAN tag: the real type comes 4 bytes later
        at += kVlanTag;
        if (len < at) return FrameStatus::TooShort;
        type = load_be<std::uint16_t>(p + 16);
    }
    if (LE_UNLIKELY(type != 0x0800)) return FrameStatus::NotIpv4;

    const std::uint8_t* ip = p + at;
    const std::size_t left = len - at;  // everything after Ethernet, padding included
    if (LE_UNLIKELY(left < kIpv4Header)) return FrameStatus::TooShort;
    if (LE_UNLIKELY((ip[0] >> 4) != 4)) return FrameStatus::NotIpv4;
    const std::size_t header = (ip[0] & 15U) * 4U;  // more than 20 when it has options
    if (LE_UNLIKELY(header < kIpv4Header)) return FrameStatus::BadIpHeader;
    if (LE_UNLIKELY(left < header)) return FrameStatus::TooShort;
    if (LE_UNLIKELY(ipv4_header_sum(ip, header) != 0xFFFF)) return FrameStatus::BadIpHeader;
    const std::size_t total = load_be<std::uint16_t>(ip + 2);
    if (LE_UNLIKELY(total < header)) return FrameStatus::BadIpHeader;
    if (LE_UNLIKELY(total > left)) return FrameStatus::TooShort;
    // "More fragments" bit or an offset. Later pieces have no UDP header at all.
    if (LE_UNLIKELY((load_be<std::uint16_t>(ip + 6) & 0x3FFF) != 0)) return FrameStatus::Fragment;
    if (LE_UNLIKELY(ip[9] != IPPROTO_UDP)) return FrameStatus::NotUdp;

    // Ethernet pads small frames to 60 bytes. Using the length from the UDP
    // header, not the frame's, keeps that padding out of the payload.
    const std::uint8_t* udp = ip + header;
    if (LE_UNLIKELY(total - header < kUdpHeader)) return FrameStatus::BadUdpLength;
    const std::size_t udp_len = load_be<std::uint16_t>(udp + 4);
    if (LE_UNLIKELY(udp_len < kUdpHeader || udp_len > total - header))
        return FrameStatus::BadUdpLength;
    out.payload = udp + kUdpHeader;
    out.len = udp_len - kUdpHeader;
    out.dst_ip = load_be<std::uint32_t>(ip + 16);
    out.dst_port = load_be<std::uint16_t>(udp + 2);
    return FrameStatus::Ok;
}

}  // namespace le::net

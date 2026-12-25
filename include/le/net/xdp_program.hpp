#pragma once
// The small filter that runs INSIDE the kernel for every packet of one network
// card, before the normal network code. It sends our feed to the AF_XDP socket
// and lets everything else continue, so ssh, TCP and ping keep working.
//
// Normally you write this in C and compile it with clang + libbpf. We write the
// ~45 instructions by hand: no extra library, and you can see each step.
#include <linux/bpf.h>
#include <sys/syscall.h>

#include <vector>

#include "le/net/socket.hpp"

namespace le::net {

inline long bpf_call(bpf_cmd cmd, bpf_attr& attr) noexcept {
    return ::syscall(__NR_bpf, cmd, &attr, sizeof attr);
}
// bpf_attr is a union: "= {}" is only sure to clear its first member, and the
// kernel refuses a call when unused bytes are not zero.
inline bpf_attr empty_bpf_attr() noexcept {
    bpf_attr a;
    std::memset(&a, 0, sizeof a);
    return a;
}
inline std::uint64_t bpf_ptr(const void* p) noexcept { return reinterpret_cast<std::uintptr_t>(p); }

// Table "receive queue number -> AF_XDP socket", shared by the filter and us.
inline Fd make_xsk_map(std::uint32_t entries) {
    bpf_attr a = empty_bpf_attr();
    a.map_type = BPF_MAP_TYPE_XSKMAP;
    a.key_size = a.value_size = sizeof(std::uint32_t);
    a.max_entries = entries;
    Fd fd(static_cast<int>(bpf_call(BPF_MAP_CREATE, a)));
    if (!fd) throw_errno("create XSKMAP (needs root)");
    return fd;
}

// Rule for a packet: destination (address, port) is in `wanted` -> socket,
// anything else, or anything unclear -> XDP_PASS (the kernel decides).
inline std::vector<bpf_insn> xdp_filter_code(const std::vector<sockaddr_in>& wanted, int map_fd) {
    std::vector<bpf_insn> code;
    std::vector<std::size_t> to_pass, to_redirect;  // jumps whose target is not known yet
    const auto add = [&](int op, int dst, int src, int off, std::uint32_t imm) {
        bpf_insn i{};
        i.code = static_cast<std::uint8_t>(op);
        i.dst_reg = static_cast<std::uint8_t>(dst & 15);
        i.src_reg = static_cast<std::uint8_t>(src & 15);
        i.off = static_cast<std::int16_t>(off);
        i.imm = static_cast<std::int32_t>(imm);
        code.push_back(i);
    };
    const auto pass_if = [&](int op, int dst, int src, std::uint32_t imm) {
        to_pass.push_back(code.size());
        add(op, dst, src, 0, imm);
    };
    constexpr int kLoad = BPF_LDX | BPF_MEM;  // dst = *(size*)(src + off)
    constexpr int kMovReg = BPF_ALU64 | BPF_MOV | BPF_X, kMov = BPF_ALU64 | BPF_MOV | BPF_K;
    constexpr int kAddReg = BPF_ALU64 | BPF_ADD | BPF_X, kAdd = BPF_ALU64 | BPF_ADD | BPF_K;
    constexpr int kAnd = BPF_ALU64 | BPF_AND | BPF_K, kShl = BPF_ALU64 | BPF_LSH | BPF_K;
    constexpr int kJne = BPF_JMP | BPF_JNE | BPF_K, kJltReg = BPF_JMP | BPF_JLT | BPF_X;
    // Numbers in the packet are big-endian and loaded as they are. It is cheaper
    // to swap the constants once, here, than every packet.
    const std::uint32_t vlan = htons(0x8100), ipv4 = htons(0x0800), fragment = htons(0x3FFF);

    // clang-format off
    // The kernel's verifier reads this code before it may run. It demands that
    // every read of the packet comes after a compare with data_end.
    // r2 = end of packet, r3 = where we are, r4 = end of what we want to read.
    //  operation           dst src off imm
    add(kLoad | BPF_W,       6, 1, offsetof(xdp_md, rx_queue_index), 0);
    add(kLoad | BPF_W,       2, 1, offsetof(xdp_md, data_end), 0);
    add(kLoad | BPF_W,       3, 1, offsetof(xdp_md, data), 0);
    // ---- Ethernet, with room for one VLAN tag (shorter than that = not ours)
    add(kMovReg,             4, 3, 0, 0);
    add(kAdd,                4, 0, 0, 18);
    pass_if(kJltReg,         2, 4, 0);          // data_end < r4: too short
    add(kLoad | BPF_H,       5, 3, 12, 0);      // r5 = type of what follows
    add(kAdd,                3, 0, 0, 14);
    add(kJne,                5, 0, 2, vlan);    // no tag: skip the next two
    add(kLoad | BPF_H,       5, 3, 2, 0);
    add(kAdd,                3, 0, 0, 4);
    pass_if(kJne,            5, 0, ipv4);
    // ---- IPv4
    add(kMovReg,             4, 3, 0, 0);
    add(kAdd,                4, 0, 0, 20);
    pass_if(kJltReg,         2, 4, 0);
    add(kLoad | BPF_B,       0, 3, 9, 0);       // protocol
    pass_if(kJne,            0, 0, IPPROTO_UDP);
    add(kLoad | BPF_H,       0, 3, 6, 0);       // fragments go to the kernel, which
    add(kAnd,                0, 0, 0, fragment);  // can put them together
    pass_if(kJne,            0, 0, 0);
    add(kLoad | BPF_W,       7, 3, 16, 0);      // r7 = destination address
    add(kLoad | BPF_B,       5, 3, 0, 0);       // version (4 bits) | header words (4 bits)
    add(kMovReg,             0, 5, 0, 0);
    add(kAnd,                0, 0, 0, 0xF0);
    pass_if(kJne,            0, 0, 0x40);
    add(kAnd,                5, 0, 0, 0x0F);
    add(kShl,                5, 0, 0, 2);       // r5 = header bytes
    pass_if(BPF_JMP | BPF_JLT | BPF_K, 5, 0, 20);
    add(kAddReg,             3, 5, 0, 0);
    // ---- UDP
    add(kMovReg,             4, 3, 0, 0);
    add(kAdd,                4, 0, 0, 8);
    pass_if(kJltReg,         2, 4, 0);
    add(kLoad | BPF_H,       8, 3, 2, 0);       // r8 = destination port
    // ---- one address + port compare per feed. JMP32 looks at 32 bits only: a
    // 64-bit compare would copy the constant's top bit upwards, and then never
    // match an address that ends in .128 or more.
    for (const sockaddr_in& w : wanted) {
        add(BPF_JMP32 | BPF_JNE | BPF_K, 7, 0, 2, w.sin_addr.s_addr);
        add(kJne,            8, 0, 1, w.sin_port);
        to_redirect.push_back(code.size());
        add(BPF_JMP | BPF_JA, 0, 0, 0, 0);
    }
    const std::size_t pass = code.size();
    add(kMov,                0, 0, 0, XDP_PASS);
    add(BPF_JMP | BPF_EXIT,  0, 0, 0, 0);
    // ---- return bpf_redirect_map(map, queue, XDP_PASS). The last argument is
    // the answer when no socket serves this queue: again, let the kernel have it.
    const std::size_t redirect = code.size();
    add(BPF_LD | BPF_DW | BPF_IMM, 1, BPF_PSEUDO_MAP_FD, 0, static_cast<std::uint32_t>(map_fd));
    add(0,                   0, 0, 0, 0);       // second half of the 16-byte load
    add(kMovReg,             2, 6, 0, 0);
    add(kMov,                3, 0, 0, XDP_PASS);
    add(BPF_JMP | BPF_CALL,  0, 0, 0, BPF_FUNC_redirect_map);
    add(BPF_JMP | BPF_EXIT,  0, 0, 0, 0);
    // clang-format on

    // A jump counts from the instruction after itself.
    for (const auto i : to_pass) code[i].off = static_cast<std::int16_t>(pass - i - 1);
    for (const auto i : to_redirect) code[i].off = static_cast<std::int16_t>(redirect - i - 1);
    return code;
}

inline Fd load_xdp_filter(const std::vector<sockaddr_in>& wanted, const Fd& map) {
    const auto code = xdp_filter_code(wanted, map.get());
    static constexpr char kLicense[] = "MIT";  // our helper calls do not require GPL
    static constexpr char kName[] = "le_feed_filter";
    bpf_attr a = empty_bpf_attr();
    a.prog_type = BPF_PROG_TYPE_XDP;
    a.expected_attach_type = BPF_XDP;
    a.insn_cnt = static_cast<std::uint32_t>(code.size());
    a.insns = bpf_ptr(code.data());
    a.license = bpf_ptr(kLicense);
    std::memcpy(a.prog_name, kName, sizeof kName);
    Fd fd(static_cast<int>(bpf_call(BPF_PROG_LOAD, a)));
    if (fd) return fd;
    // Refused. Ask again with a log, because "invalid argument" helps nobody.
    const int first_error = errno;
    std::vector<char> log(64 * 1024);
    a.log_level = 1;
    a.log_size = static_cast<std::uint32_t>(log.size());
    a.log_buf = bpf_ptr(log.data());
    fd = Fd(static_cast<int>(bpf_call(BPF_PROG_LOAD, a)));
    if (fd) return fd;
    errno = first_error;
    throw_errno("load XDP filter (needs root) " + std::string(log.data()));
}

// Hooks the filter to a card. The hook lives exactly as long as the returned
// descriptor: if we crash, the kernel closes it and the card is back to normal.
// `flags` = XDP_FLAGS_DRV_MODE or XDP_FLAGS_SKB_MODE. Empty Fd + errno on failure.
inline Fd attach_xdp(const Fd& program, unsigned ifindex, std::uint32_t flags) noexcept {
    bpf_attr a = empty_bpf_attr();
    a.link_create.prog_fd = static_cast<std::uint32_t>(program.get());
    a.link_create.target_ifindex = ifindex;
    a.link_create.attach_type = BPF_XDP;
    a.link_create.flags = flags;
    return Fd(static_cast<int>(bpf_call(BPF_LINK_CREATE, a)));
}

}  // namespace le::net

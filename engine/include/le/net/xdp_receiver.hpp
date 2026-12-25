#pragma once
// Receives UDP feeds through AF_XDP: the kernel puts whole packets into memory
// that we share with it, and we read them without any system call.
//
//      fill ring:  we  -> kernel   "these frames are empty, use them"
//      rx ring:  kernel -> us      "these frames hold packets"
//
// Both are single-producer single-consumer rings, the same idea as SpscQueue,
// only with the kernel on the other side. Each frame is always in exactly one
// place: the fill ring, the kernel, the rx ring, or our hands.
//
// Needs root (CAP_NET_ADMIN + CAP_BPF + CAP_NET_RAW). See decision 029.
#include <linux/if_link.h>
#include <linux/if_xdp.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <atomic>
#include <bit>

#include "le/common/clock.hpp"
#include "le/memory/mapped_array.hpp"
#include "le/net/xdp_frame.hpp"
#include "le/net/xdp_program.hpp"

namespace le::net {

// Best first. The constructor walks down this list until one works.
enum class XdpMode : std::uint8_t {
    NativeZeroCopy,  // the card writes straight into our memory (needs driver support)
    NativeCopy,      // filter runs in the driver, then the kernel copies the packet to us
    GenericCopy,     // works on any card, but only after the kernel built its own packet
};
inline const char* to_string(XdpMode m) noexcept {
    switch (m) {
        case XdpMode::NativeZeroCopy: return "native, zero copy";
        case XdpMode::NativeCopy: return "native, copy";
        case XdpMode::GenericCopy: return "generic, copy";
    }
    return "?";
}

struct XdpConfig {
    std::string interface;                        // "eth0"
    std::uint32_t queue = 0;                      // receive queue of the card
    std::uint32_t frames = 4096;                  // packets that may wait for us; power of two
    XdpMode first_try = XdpMode::NativeZeroCopy;  // skip better modes (for comparisons)
};

struct XdpStats {
    std::uint64_t packets = 0;    // delivered from the ring
    std::uint64_t malformed = 0;  // passed the filter, refused by parse_udp_frame
    // Delivered by the normal socket. A few are fine (fragments). If ALL packets
    // come this way, the card puts the feed on another queue than config.queue.
    std::uint64_t fallback = 0;
    // No free frame, or the packet did not fit one. With zero copy the card itself
    // drops packets, and only its own counters (ethtool -S) know.
    std::uint64_t dropped = 0;
};

// One of the shared rings. Indexes only ever grow (and wrap at 2^32).
template <class T>
class XdpRing {
public:
    XdpRing() = default;
    XdpRing(int fd, std::uint64_t which, const xdp_ring_offset& o, std::uint32_t entries)
        : bytes_(o.desc + entries * sizeof(T)), mask_(entries - 1) {
        void* p = mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd,
                       static_cast<off_t>(which));
        if (p == MAP_FAILED) throw_errno("mmap AF_XDP ring");
        base_ = static_cast<std::uint8_t*>(p);
        producer_ = reinterpret_cast<std::uint32_t*>(base_ + o.producer);
        consumer_ = reinterpret_cast<std::uint32_t*>(base_ + o.consumer);
        flags_ = reinterpret_cast<std::uint32_t*>(base_ + o.flags);
        slots_ = reinterpret_cast<T*>(base_ + o.desc);
    }
    ~XdpRing() {
        if (base_) munmap(base_, bytes_);
    }
    XdpRing(XdpRing&& o) noexcept { swap(o); }
    XdpRing& operator=(XdpRing&& o) noexcept {
        swap(o);
        return *this;
    }

    LE_INLINE T& operator[](std::uint32_t i) noexcept { return slots_[i & mask_]; }
    // Acquire: once we see the new index, we also see the slots and packet bytes
    // that the kernel wrote before it.
    LE_INLINE std::uint32_t produced() const noexcept {
        return std::atomic_ref<std::uint32_t>(*producer_).load(std::memory_order_acquire);
    }
    // Release: the kernel must not see the new index before our writes to the
    // slots, nor reuse a slot that we are still reading.
    LE_INLINE void set_produced(std::uint32_t v) noexcept {
        std::atomic_ref<std::uint32_t>(*producer_).store(v, std::memory_order_release);
    }
    LE_INLINE void set_consumed(std::uint32_t v) noexcept {
        std::atomic_ref<std::uint32_t>(*consumer_).store(v, std::memory_order_release);
    }
    LE_INLINE bool needs_wakeup() const noexcept {
        return (std::atomic_ref<std::uint32_t>(*flags_).load(std::memory_order_relaxed) &
                XDP_RING_NEED_WAKEUP) != 0;
    }

private:
    void swap(XdpRing& o) noexcept {
        std::swap(base_, o.base_);
        std::swap(bytes_, o.bytes_);
        std::swap(producer_, o.producer_);
        std::swap(consumer_, o.consumer_);
        std::swap(flags_, o.flags_);
        std::swap(slots_, o.slots_);
        std::swap(mask_, o.mask_);
    }
    std::uint8_t* base_ = nullptr;
    std::size_t bytes_ = 0;
    std::uint32_t *producer_ = nullptr, *consumer_ = nullptr, *flags_ = nullptr;
    T* slots_ = nullptr;
    std::uint32_t mask_ = 0;
};

// IPv4 address of a network card in the current namespace.
inline std::string interface_ipv4(const std::string& name) {
    const Fd fd = make_socket(SOCK_DGRAM);
    ifreq r{};
    if (name.empty() || name.size() >= sizeof r.ifr_name)
        throw std::invalid_argument("bad interface name '" + name + "'");
    std::memcpy(r.ifr_name, name.data(), name.size());
    if (ioctl(fd.get(), SIOCGIFADDR, &r) != 0) throw_errno("no IPv4 address on '" + name + "'");
    sockaddr_in a;
    std::memcpy(&a, &r.ifr_addr, sizeof a);
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a.sin_addr, text, sizeof text);
    return text;
}

class XdpReceiver {
public:
    // Kernel headroom takes 256 bytes of each frame. The rest holds a full
    // 1500-byte packet. Bigger ("jumbo") packets are dropped and counted.
    static constexpr std::uint32_t kFrameSize = 2048;
    static constexpr std::uint32_t kBatch = 64;

    // All feeds of one card go into ONE receiver, because a card has room for
    // one filter program. Throws when AF_XDP can not be used at all.
    XdpReceiver(const XdpConfig& cfg, const std::vector<Endpoint>& feeds) : cfg_(cfg) {
        if (!std::has_single_bit(cfg.frames) || cfg.frames < kBatch || cfg.frames > 65536)
            throw std::invalid_argument("xdp: frames must be a power of two, 64 to 65536");
        if (feeds.empty() || feeds.size() > 16)
            throw std::invalid_argument("xdp: between 1 and 16 feeds");
        std::vector<sockaddr_in> wanted;
        for (const Endpoint& e : feeds) {
            wanted.push_back(to_sockaddr(e));
            if (e.port == 0 || wanted.back().sin_addr.s_addr == INADDR_ANY)
                throw std::invalid_argument("xdp: a feed needs an exact address and port");
        }
        const std::string ip = interface_ipv4(cfg.interface);
        ifindex_ = if_nametoindex(cfg.interface.c_str());

        // Normal sockets next to the fast path. They have three jobs:
        //  * joining a multicast group: the kernel then sends the IGMP message
        //    that makes switches deliver the group. AF_XDP can not do that;
        //  * keeping the port ours;
        //  * catching what the filter leaves to the kernel (fragments, packets
        //    on other queues, packets before the filter was attached).
        for (const Endpoint& e : feeds) fallback_.push_back(udp_receiver(e, ip));
        fallback_buffer_.resize(65536);

        memory_ = MappedArray<std::uint8_t>(std::size_t{cfg.frames} * kFrameSize, Pages::Prefault);
        map_ = make_xsk_map(cfg.queue + 1);
        program_ = load_xdp_filter(wanted, map_);
        open_best_mode();
        // The switch: from here on the filter finds our socket.
        bpf_attr a = empty_bpf_attr();
        const int value = socket_.get();
        a.map_fd = static_cast<std::uint32_t>(map_.get());
        a.key = bpf_ptr(&cfg_.queue);
        a.value = bpf_ptr(&value);
        if (bpf_call(BPF_MAP_UPDATE_ELEM, a) != 0) throw_errno("put AF_XDP socket into map");
    }
    ~XdpReceiver() { link_.reset(); }  // first stop the redirecting, then free the rest
    XdpReceiver(const XdpReceiver&) = delete;
    XdpReceiver& operator=(const XdpReceiver&) = delete;

    // Calls on_payload(const uint8_t*, size_t) for up to `max` waiting packets
    // and returns how many there were. Never blocks. The pointer is valid only
    // during the call: afterwards the kernel may write a new packet there.
    template <class OnPayload>
    LE_INLINE std::size_t poll(OnPayload&& on_payload, std::uint32_t max = kBatch) {
        const std::uint32_t n = std::min(rx_.produced() - rx_next_, max);
        for (std::uint32_t i = 0; i < n; ++i) {
            const xdp_desc d = rx_[rx_next_ + i];
            UdpFrame f;
            if (LE_LIKELY(parse_udp_frame(&memory_[d.addr], d.len, f) == FrameStatus::Ok)) {
                ++stats_.packets;
                on_payload(f.payload, f.len);
            } else {
                ++stats_.malformed;
            }
            // d.addr points behind the headroom; the fill ring wants the frame's start.
            // There is always room: the ring has as many slots as frames exist.
            fill_[fill_next_ + i] = d.addr & ~std::uint64_t{kFrameSize - 1};
        }
        if (n != 0) {  // one index write per batch, not per packet
            rx_next_ += n;
            fill_next_ += n;
            rx_.set_consumed(rx_next_);
            fill_.set_produced(fill_next_);
        }
        // Some drivers stop looking at the fill ring when it was empty for a while.
        if (LE_UNLIKELY(fill_.needs_wakeup())) wake_driver();
        if (LE_UNLIKELY(++polls_ % kFallbackEvery == 0)) return n + poll_fallback(on_payload);
        return n;
    }

    // Reads the normal sockets. poll() does it now and then by itself: it costs
    // a system call per feed, which is what we came here to avoid.
    template <class OnPayload>
    LE_COLD std::size_t poll_fallback(OnPayload&& on_payload) {
        std::size_t got = 0;
        for (const Fd& fd : fallback_) {
            for (std::uint32_t i = 0; i < kBatch; ++i) {
                const std::size_t n =
                    udp_recv(fd, fallback_buffer_.data(), fallback_buffer_.size());
                if (n == 0) break;
                ++got;
                on_payload(static_cast<const std::uint8_t*>(fallback_buffer_.data()), n);
            }
        }
        stats_.fallback += got;
        return got;
    }

    XdpMode mode() const noexcept { return mode_; }
    const Fd& program() const noexcept { return program_; }
    XdpStats stats() const noexcept {  // a system call: not for the hot path
        XdpStats s = stats_;
        xdp_statistics k{};
        socklen_t len = sizeof k;
        if (getsockopt(socket_.get(), SOL_XDP, XDP_STATISTICS, &k, &len) == 0)
            s.dropped = k.rx_dropped + k.rx_ring_full;
        return s;
    }

private:
    static constexpr std::uint64_t kFallbackEvery = 16384;

    void open_best_mode() {
        std::string why;
        const auto failed = [&](const char* step, XdpMode m) {
            why += std::string("\n  ") + to_string(m) + ": " + step + ": " + std::strerror(errno);
        };
        for (const XdpMode m :
             {XdpMode::NativeZeroCopy, XdpMode::NativeCopy, XdpMode::GenericCopy}) {
            if (m < cfg_.first_try) continue;
            link_.reset();
            link_ = attach_xdp(program_, ifindex_,
                               m == XdpMode::GenericCopy ? XDP_FLAGS_SKB_MODE : XDP_FLAGS_DRV_MODE);
            if (!link_) {
                // Somebody else's program. Another mode will not help, and
                // pushing it out could cut a network that is not ours.
                if (errno == EBUSY || errno == EEXIST)
                    throw_errno("'" + cfg_.interface + "' already has an XDP program");
                failed("attach", m);
                continue;
            }
            open_socket();
            if (bind_socket(m == XdpMode::NativeZeroCopy ? XDP_ZEROCOPY : XDP_COPY)) {
                mode_ = m;
                return;
            }
            failed("bind", m);
        }
        throw std::runtime_error("AF_XDP does not work on '" + cfg_.interface + "':" + why);
    }

    // A fresh socket for every try: a failed bind may leave the old one half used.
    void open_socket() {
        rx_ = {};
        fill_ = {};
        completion_ = {};
        socket_ = Fd(::socket(AF_XDP, SOCK_RAW | SOCK_CLOEXEC, 0));
        if (!socket_) throw_errno("AF_XDP socket (needs root)");
        xdp_umem_reg reg{};
        reg.addr = bpf_ptr(&memory_[0]);
        reg.len = memory_.size();
        reg.chunk_size = kFrameSize;
        if (setsockopt(socket_.get(), SOL_XDP, XDP_UMEM_REG, &reg, sizeof reg) != 0)
            throw_errno("XDP_UMEM_REG");
        // We never send, but the kernel refuses to bind without a completion ring
        // (the ring that would tell us which sent frames are free again).
        const int frames = static_cast<int>(cfg_.frames);
        set_option(socket_, SOL_XDP, XDP_UMEM_FILL_RING, frames, "XDP_UMEM_FILL_RING");
        set_option(socket_, SOL_XDP, XDP_UMEM_COMPLETION_RING, 64, "XDP_UMEM_COMPLETION_RING");
        set_option(socket_, SOL_XDP, XDP_RX_RING, frames, "XDP_RX_RING");
        xdp_mmap_offsets o{};
        socklen_t len = sizeof o;
        if (getsockopt(socket_.get(), SOL_XDP, XDP_MMAP_OFFSETS, &o, &len) != 0)
            throw_errno("XDP_MMAP_OFFSETS");
        const int fd = socket_.get();
        rx_ = {fd, XDP_PGOFF_RX_RING, o.rx, cfg_.frames};
        fill_ = {fd, XDP_UMEM_PGOFF_FILL_RING, o.fr, cfg_.frames};
        completion_ = {fd, XDP_UMEM_PGOFF_COMPLETION_RING, o.cr, 64};
        for (std::uint32_t i = 0; i < cfg_.frames; ++i) fill_[i] = std::uint64_t{i} * kFrameSize;
        rx_next_ = 0;
        fill_next_ = cfg_.frames;
        fill_.set_produced(fill_next_);
    }

    bool bind_socket(std::uint16_t copy_flag) {
        sockaddr_xdp a{};
        a.sxdp_family = AF_XDP;
        a.sxdp_ifindex = ifindex_;
        a.sxdp_queue_id = cfg_.queue;
        a.sxdp_flags = static_cast<std::uint16_t>(copy_flag | XDP_USE_NEED_WAKEUP);
        // The kernel frees a queue a moment AFTER the last owner closed it. So
        // "busy" right after a restart is normal: wait for it, but not forever.
        for (const std::uint64_t end = mono_ns() + 1'000'000'000;;) {
            if (::bind(socket_.get(), reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0)
                return true;
            if (errno != EBUSY || mono_ns() > end) return false;
            usleep(1000);
        }
    }

    LE_COLD void wake_driver() noexcept {
        (void)::recvfrom(socket_.get(), nullptr, 0, MSG_DONTWAIT, nullptr, nullptr);
    }

    // Hot members first, so that they share cache lines with each other only.
    XdpRing<xdp_desc> rx_;
    XdpRing<std::uint64_t> fill_;
    std::uint32_t rx_next_ = 0, fill_next_ = 0;
    std::uint64_t polls_ = 0;
    XdpStats stats_;
    MappedArray<std::uint8_t> memory_;  // the frames ("UMEM")

    XdpConfig cfg_;
    XdpMode mode_ = XdpMode::GenericCopy;
    unsigned ifindex_ = 0;
    XdpRing<std::uint64_t> completion_;
    std::vector<Fd> fallback_;
    std::vector<std::uint8_t> fallback_buffer_;
    Fd map_, program_, socket_, link_;
};

}  // namespace le::net

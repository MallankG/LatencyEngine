#pragma once
// MoldUDP64: Nasdaq's framing for sending a numbered message stream over UDP.
// UDP may lose, repeat or reorder packets. The numbers let a receiver notice.
//
//   header (20 bytes): session[10] | sequence u64 | count u16   (big-endian)
//   then `count` times: length u16 | message bytes
//   count 0      = heartbeat, sequence is the NEXT number to be sent
//   count 0xFFFF = end of session
//   A retransmit request is a bare header: "send me `count` from `sequence`".
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <stdexcept>

#include "le/itch/codec.hpp"
#include "le/memory/mapped_array.hpp"

namespace le::net {

using MoldSession = std::array<char, 10>;

inline constexpr std::size_t kMoldHeader = 20;
inline constexpr std::size_t kMoldMaxPacket = 1400;  // stays under one 1500-byte Ethernet frame
inline constexpr std::uint16_t kMoldEnd = 0xFFFF;

struct MoldHeader {
    MoldSession session;
    std::uint64_t sequence;
    std::uint16_t count;
};
LE_INLINE void write_mold_header(std::uint8_t* p, const MoldHeader& h) noexcept {
    std::memcpy(p, h.session.data(), 10);
    itch::store_be<std::uint64_t>(p + 10, h.sequence);
    itch::store_be<std::uint16_t>(p + 18, h.count);
}
LE_INLINE MoldHeader read_mold_header(const std::uint8_t* p) noexcept {
    MoldHeader h;
    std::memcpy(h.session.data(), p, 10);
    h.sequence = itch::load_be<std::uint64_t>(p + 10);
    h.count = itch::load_be<std::uint16_t>(p + 18);
    return h;
}

// Packs messages into packets. `send(const uint8_t*, size_t)` puts one on the wire.
class MoldPacketizer {
public:
    explicit MoldPacketizer(const MoldSession& session, std::uint64_t first_sequence = 1)
        : session_(session), sequence_(first_sequence) {}

    template <class Send>
    LE_INLINE void add(const std::uint8_t* msg, std::size_t len, Send&& send) {
        if (size_ + 2 + len > kMoldMaxPacket) flush(send);
        itch::store_be<std::uint16_t>(buf_ + size_, static_cast<std::uint16_t>(len));
        std::memcpy(buf_ + size_ + 2, msg, len);
        size_ += 2 + len;
        ++count_;
    }
    template <class Send>
    LE_INLINE void flush(Send&& send) {
        if (count_ == 0) return;
        write_mold_header(buf_, {session_, sequence_, count_});
        send(static_cast<const std::uint8_t*>(buf_), size_);
        sequence_ += count_;
        count_ = 0;
        size_ = kMoldHeader;
    }
    // Heartbeat (count 0) or end of session. Call only right after flush().
    template <class Send>
    void control(std::uint16_t count, Send&& send) {
        write_mold_header(buf_, {session_, sequence_, count});
        send(static_cast<const std::uint8_t*>(buf_), kMoldHeader);
    }

private:
    MoldSession session_;
    std::uint64_t sequence_;  // of the first message in the open packet
    std::size_t size_ = kMoldHeader;
    std::uint16_t count_ = 0;
    std::uint8_t buf_[kMoldMaxPacket];
};
// Largest message that fits a packet on its own. Bigger ones must not be added.
inline constexpr std::size_t kMoldMaxMessage = kMoldMaxPacket - kMoldHeader - 2;

// The last N messages, kept so lost ones can be sent again. Old ones are overwritten.
class MoldHistory {
public:
    struct Slot {  // exactly one cache line
        std::uint16_t len;
        std::uint8_t data[62];
    };
    static_assert(sizeof(Slot) == 64 && sizeof(Slot::data) >= itch::kMaxMessage);

    explicit MoldHistory(std::size_t capacity) : slots_(checked(capacity), Pages::Prefault) {}

    LE_INLINE void push(const std::uint8_t* msg, std::size_t len) noexcept {
        Slot& s = slots_[next_ & (slots_.size() - 1)];
        s.len = static_cast<std::uint16_t>(len);
        std::memcpy(s.data, msg, len);
        ++next_;
    }
    std::uint64_t next() const noexcept { return next_; }
    std::uint64_t oldest() const noexcept {
        return next_ - 1 > slots_.size() ? next_ - slots_.size() : 1;
    }
    const Slot& operator[](std::uint64_t seq) const noexcept {
        return slots_[seq & (slots_.size() - 1)];
    }

private:
    static std::size_t checked(std::size_t n) {
        if (!std::has_single_bit(n))
            throw std::invalid_argument("history size must be a power of two");
        return n;
    }
    MappedArray<Slot> slots_;
    std::uint64_t next_ = 1;
};

enum class MoldStatus : std::uint8_t {
    Delivered,     // at least one new message was handed over
    Duplicate,     // all of it was seen before (the slower of the A/B copies)
    Heartbeat,     // nothing new, and nothing missing
    Gap,           // something before this packet is missing; its messages wait
    EndOfSession,
    WrongSession,  // from another run of the exchange
    Malformed,     // lengths do not add up; nothing was delivered
};

// Turns packets from any mix of sources (feed A, feed B, retransmissions) into
// one gap-free stream. A/B arbitration needs no extra code: both feeds go in
// here, the first copy of a number wins and the second is a duplicate.
//
// While something is missing, later messages wait in a fixed-size buffer and only
// the missing ones are asked for ("selective repeat"). Messages that are too far
// ahead for the buffer are dropped and asked for again later, which is what
// "go-back-N" does with everything.
class MoldReceiver {
public:
    // Messages the buffer can look ahead. 64 bytes each, so 256 KB, which is not
    // touched as long as nothing is missing.
    static constexpr std::uint64_t kWindow = 4096;
    // ~55 packets: small enough to fit a default kernel receive buffer.
    static constexpr std::uint64_t kMaxRequest = 2048;
    static_assert(kMaxRequest <= kWindow);
    // How long a packet's word counts, in request timeouts: 200 * 5 ms = 1 s,
    // which is ten heartbeats of the exchange.
    static constexpr std::uint64_t kClaimTimeouts = 200;

    template <class Deliver>
    LE_INLINE MoldStatus on_packet(const std::uint8_t* p, std::size_t len, Deliver&& deliver) {
        if (LE_UNLIKELY(len < kMoldHeader)) return MoldStatus::Malformed;
        const MoldHeader h = read_mold_header(p);
        const bool control = h.count == 0 || h.count == kMoldEnd;
        const std::uint64_t n = control ? 0 : h.count;
        // Check every length BEFORE delivering anything, so that a broken packet
        // has no effect at all instead of half an effect.
        if (LE_UNLIKELY(h.sequence == 0 || h.sequence + n < h.sequence || !lengths_ok(p, len, n)))
            return MoldStatus::Malformed;
        if (LE_UNLIKELY(!have_session_)) {
            session_ = h.session;
            have_session_ = true;
            if (holding_) expected_ = h.sequence;
        } else if (LE_UNLIKELY(h.session != session_)) {
            return MoldStatus::WrongSession;
        }

        const std::uint64_t end = h.sequence + n;  // one past the last message
        if (end > seen_end_) seen_end_ = end;
        if (end > recent_end_) recent_end_ = end;
        if (LE_UNLIKELY(h.sequence > expected_ || holding_)) {
            keep(p, h.sequence, n);
            return MoldStatus::Gap;
        }
        if (control) {
            if (in_gap()) return MoldStatus::Gap;
            return h.count == 0 ? MoldStatus::Heartbeat : MoldStatus::EndOfSession;
        }
        if (end <= expected_) return MoldStatus::Duplicate;

        std::uint64_t skip = expected_ - h.sequence;  // messages we already have
        const std::uint8_t* m = p + kMoldHeader;
        for (std::uint64_t i = 0; i < n; ++i) {
            const std::size_t mlen = itch::load_be<std::uint16_t>(m);
            if (skip != 0) {
                --skip;
            } else {
                ++expected_;
                deliver(m + 2, mlen);
            }
            m += 2 + mlen;
        }
        // The hole may be filled now: go on with what has been waiting behind it.
        if (LE_UNLIKELY(seen_end_ > expected_)) deliver_waiting(deliver);
        return MoldStatus::Delivered;
    }

    std::uint64_t expected() const noexcept { return expected_; }
    bool in_gap() const noexcept { return seen_end_ > expected_ || holding_; }
    bool have_session() const noexcept { return have_session_; }
    const MoldSession& session() const noexcept { return session_; }

    // Joining late with a snapshot: hold() before the first packet, then nothing
    // is delivered and everything waits. join() once the snapshot is loaded: go on
    // with number `next`. join(1) = no snapshot, get everything by retransmission.
    void hold() noexcept { holding_ = true; }
    template <class Deliver>
    void join(std::uint64_t next, Deliver&& deliver) {
        holding_ = false;
        expected_ = next;
        seen_end_ = std::max(seen_end_, next);
        deliver_waiting(deliver);
    }

    // Writes a 20-byte retransmit request if one should go out now. Call again
    // until it says no: with several holes there is one request for each. After
    // asking, stay quiet until `timeout` ticks passed without any progress, so a
    // slow answer does not turn into a flood of requests.
    bool make_request(std::uint8_t* out, std::uint64_t now, std::uint64_t timeout) noexcept {
        if (!in_gap() || holding_ || !have_session_) return false;
        // One forged packet with a huge number would leave us waiting for messages
        // that do not exist. But the real exchange repeats how far it is with every
        // packet, at least with its heartbeats. So believe only the highest number
        // seen lately. If that was too low, the next real packet corrects it.
        if (now - claims_since_ >= kClaimTimeouts * timeout) {
            claims_since_ = now;
            if (recent_end_ != 0) seen_end_ = std::max(recent_end_, expected_);
            recent_end_ = 0;
            asked_to_ = std::min(asked_to_, seen_end_);
            if (!in_gap()) return false;
        }
        if (expected_ != stuck_at_) {
            stuck_at_ = expected_;
            stuck_since_ = now;
        } else if (asked_to_ > expected_ && now - stuck_since_ >= timeout) {
            // Question or answer got lost. Only the first hole blocks us, so
            // repeat only that one.
            stuck_since_ = now;
            write_request(out, expected_);
            return true;
        }
        std::uint64_t from = std::max(asked_to_, expected_);
        const std::uint64_t limit = std::min(seen_end_, expected_ + kMaxRequest);
        while (from < limit && waiting(from)) ++from;
        asked_to_ = from;
        if (from >= limit) return false;
        asked_to_ = write_request(out, from);
        return true;
    }

private:
    static LE_INLINE bool lengths_ok(const std::uint8_t* p, std::size_t len, std::uint64_t n) {
        std::size_t at = kMoldHeader;
        for (std::uint64_t i = 0; i < n; ++i) {
            if (len - at < 2) return false;
            const std::size_t mlen = itch::load_be<std::uint16_t>(p + at);
            at += 2;
            if (len - at < mlen) return false;
            at += mlen;
        }
        return at == len;
    }

    struct Slot {  // one cache line
        std::uint64_t seq;  // which message is in here. 0 = never used
        std::uint16_t len;
        std::uint8_t data[54];
    };
    static_assert(sizeof(Slot) == 64 && sizeof(Slot::data) >= itch::kMaxMessage);

    // Slots are never cleared: a slot counts only if it carries the wanted number.
    bool waiting(std::uint64_t seq) const noexcept { return slots_[seq % kWindow].seq == seq; }

    LE_COLD void keep(const std::uint8_t* p, std::uint64_t seq, std::uint64_t n) noexcept {
        const std::uint8_t* m = p + kMoldHeader;
        for (std::uint64_t i = 0; i < n; ++i, ++seq) {
            const std::size_t mlen = itch::load_be<std::uint16_t>(m);
            // seq - expected_ is huge for old numbers, so this drops both the ones
            // we already have and the ones too far ahead.
            if (seq - expected_ < kWindow && mlen <= sizeof(Slot::data)) {
                Slot& s = slots_[seq % kWindow];
                s.seq = seq;
                s.len = static_cast<std::uint16_t>(mlen);
                std::memcpy(s.data, m + 2, mlen);
            }
            m += 2 + mlen;
        }
    }
    template <class Deliver>
    LE_COLD void deliver_waiting(Deliver& deliver) {
        while (waiting(expected_)) {
            const Slot& s = slots_[expected_ % kWindow];
            ++expected_;
            deliver(static_cast<const std::uint8_t*>(s.data), std::size_t{s.len});
        }
    }
    // Asks for the hole that starts at `from`. Returns its end.
    std::uint64_t write_request(std::uint8_t* out, std::uint64_t from) const noexcept {
        const std::uint64_t limit = std::min(seen_end_, from + kMaxRequest);
        std::uint64_t to = from + 1;
        while (to < limit && !waiting(to)) ++to;
        write_mold_header(out, {session_, from, static_cast<std::uint16_t>(to - from)});
        return to;
    }

    MoldSession session_{};
    bool have_session_ = false, holding_ = false;
    std::uint64_t expected_ = 1;
    std::uint64_t seen_end_ = 1;   // one past the highest number known to exist
    std::uint64_t recent_end_ = 0, claims_since_ = 0;  // the same, but only of late
    std::uint64_t asked_to_ = 0;   // every hole below this has been asked for
    std::uint64_t stuck_at_ = 0, stuck_since_ = 0;  // expected_ has not moved since then
    MappedArray<Slot> slots_{kWindow, Pages::Prefault};
};

}  // namespace le::net

#pragma once
// Append-only file of every Command, in the order the engine processed them.
// The engine is deterministic, so replaying the file rebuilds the exact state.
//
// The file is memory-mapped: an append is a 64-byte copy with no system call.
// What that survives: the PROCESS crashing, because written pages belong to the
// kernel's page cache and the kernel still writes them out. After a power loss
// the newest commands may be missing or half written: each record carries its
// number and a checksum, so we notice and cut the file at the last good one.
// Losing nothing at all would need fsync (~ms) or a copy on a second machine,
// which is what real exchanges do.
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>

#include "le/match/messages.hpp"
#include "le/net/socket.hpp"  // Fd

namespace le {

// Records that are not for the engine. They reuse Command, so that everything in
// the file has one shape and keeps its order.
inline constexpr CmdType kNoteKeepOrders{100};  // from now on `owner` keeps orders: qty 1 / 0
inline constexpr CmdType kNoteSkipIds{101};     // order ids jumped ahead by `qty`

// Runs one journaled command. Everybody who replays must go through here.
template <class Engine, class Emit>
void replay_command(Engine& engine, const Command& c, Emit&& emit) {
    if (c.type == kNoteKeepOrders) return;
    if (c.type == kNoteSkipIds) {
        // TODO-merge: MatchingEngine needs `void skip_ids(std::uint32_t n) noexcept
        // { id_counter_ += n; }`. Used by itself as soon as it exists.
        if constexpr (requires { engine.skip_ids(c.qty); }) engine.skip_ids(c.qty);
        return;
    }
    engine.process(c, emit);
}

struct JournalRecord {  // exactly one cache line
    Command command;
    std::uint64_t seq = 0;    // 1, 2, 3... so an old or empty place is never taken for a new record
    std::uint64_t check = 0;

    // Each word times its own odd number: a change in any one word always changes
    // the sum. All multiplications can run at the same time, so it costs ~2 ns.
    // Finds accidents, not attackers.
    LE_INLINE std::uint64_t expected_check() const noexcept {
        static constexpr std::uint64_t k[7] = {
            0x9E3779B97F4A7C15, 0xBF58476D1CE4E5B9, 0x94D049BB133111EB, 0xD6E8FEB86659FD93,
            0xA0761D6478BD642F, 0xE7037ED1A0B428DB, 0x8EBC6AF09C88C6E3};
        std::uint64_t w[7];
        std::memcpy(w, this, sizeof w);  // command and seq
        std::uint64_t h = 0;
        for (int i = 0; i < 7; ++i) h += w[i] * k[i];
        return h ^ (h >> 32);
    }
    bool good(std::uint64_t want_seq) const noexcept {
        return seq == want_seq && check == expected_check();
    }
};
static_assert(sizeof(JournalRecord) == 64 && std::is_trivially_copyable_v<JournalRecord>);

struct JournalHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t record_size;
    std::uint32_t n_symbols;    // the engine must be rebuilt with the same
    std::uint32_t max_orders;   // configuration, or order ids would differ
    std::uint64_t symbols_tag;  // fingerprint of the tickers: commands hold only their number
    std::uint64_t checksum;     // over the fields above
    alignas(64) std::uint64_t count;  // records written; own cache line, changes all the time
    std::uint64_t clean;              // 1 = closed properly, everything is on the disk

    static constexpr char kMagic[8] = {'L', 'E', 'J', 'R', 'N', 'L', '\n', 0};
    static constexpr std::uint32_t kVersion = 2;
    std::uint64_t expected_checksum() const noexcept {
        std::uint64_t h = 0xcbf29ce484222325ULL;  // FNV-1a
        const auto* p = reinterpret_cast<const unsigned char*>(this);
        for (std::size_t i = 0; i < offsetof(JournalHeader, checksum); ++i)
            h = (h ^ p[i]) * 0x100000001b3ULL;
        return h;
    }
};
inline constexpr std::size_t kJournalDataOffset = 4096;  // records start on their own page
static_assert(sizeof(JournalHeader) <= kJournalDataOffset);

// What to do with a file whose end is damaged.
enum class JournalTail { Refuse, Cut };

// Read-only view of a finished (or crashed) journal. Throws if it is not valid.
class JournalReader {
public:
    explicit JournalReader(const std::string& path, JournalTail tail = JournalTail::Refuse)
        : path_(path), fd_(::open(path.c_str(), O_RDONLY | O_CLOEXEC)) {
        if (!fd_) net::throw_errno("journal: cannot open " + path);
        struct stat st {};
        if (fstat(fd_.get(), &st) != 0) net::throw_errno("journal: stat " + path);
        bytes_ = static_cast<std::size_t>(st.st_size);
        JournalHeader h{};
        if (bytes_ < kJournalDataOffset ||
            ::pread(fd_.get(), &h, sizeof h, 0) != static_cast<ssize_t>(sizeof h))
            bad("too short");
        if (std::memcmp(h.magic, JournalHeader::kMagic, 8) != 0) bad("not a journal");
        if (h.version != JournalHeader::kVersion || h.record_size != sizeof(JournalRecord))
            bad("written by an incompatible version");
        if (h.checksum != h.expected_checksum()) bad("header is corrupt");
        const std::uint64_t room = (bytes_ - kJournalDataOffset) / sizeof(JournalRecord);
        if (h.count > room && tail == JournalTail::Refuse) bad("file is shorter than its record count");
        void* p = mmap(nullptr, bytes_, PROT_READ, MAP_SHARED, fd_.get(), 0);
        if (p == MAP_FAILED) net::throw_errno("journal: mmap " + path);
        base_ = static_cast<const std::uint8_t*>(p);
        header_ = h;
        // The count is only a hint: after a power loss it can be ahead of the
        // records or behind them. The records themselves decide.
        while (good_ < room && all()[good_].good(good_ + 1)) ++good_;
        if (good_ < h.count && tail == JournalTail::Refuse) {
            munmap(p, bytes_);
            bad("damaged record. Use --recover to continue from the last good one");
        }
    }
    ~JournalReader() { munmap(const_cast<std::uint8_t*>(base_), bytes_); }
    JournalReader(const JournalReader&) = delete;
    JournalReader& operator=(const JournalReader&) = delete;

    const std::string& path() const noexcept { return path_; }
    std::uint32_t n_symbols() const noexcept { return header_.n_symbols; }
    std::uint32_t max_orders() const noexcept { return header_.max_orders; }
    std::uint64_t symbols_tag() const noexcept { return header_.symbols_tag; }
    bool clean() const noexcept { return header_.clean == 1 && lost() == 0; }
    // Records that were written but did not survive. After a power loss there can
    // be more that not even the header knows about.
    std::uint64_t lost() const noexcept { return header_.count > good_ ? header_.count - good_ : 0; }
    std::span<const JournalRecord> records() const noexcept { return {all(), good_}; }

private:
    const JournalRecord* all() const noexcept {
        return reinterpret_cast<const JournalRecord*>(base_ + kJournalDataOffset);
    }
    [[noreturn]] void bad(const char* why) const {
        throw std::runtime_error("journal " + path_ + ": " + why);
    }
    std::string path_;
    net::Fd fd_;
    std::size_t bytes_ = 0;
    const std::uint8_t* base_ = nullptr;
    JournalHeader header_{};
    std::uint64_t good_ = 0;
};

class JournalWriter {
public:
    // New file. Refuses to overwrite an existing one: that may be the only record.
    JournalWriter(const std::string& path, std::size_t n_symbols, std::uint32_t max_orders,
                  std::uint64_t capacity, std::uint64_t symbols_tag = 0)
        : fd_(::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644)),
          capacity_(capacity) {
        if (!fd_) net::throw_errno("journal: cannot create " + path);
        lock(path);
        try {
            map(path);
        } catch (...) {
            ::unlink(path.c_str());  // ours and useless
            throw;
        }
        header_ = new (base_) JournalHeader{};
        std::memcpy(header_->magic, JournalHeader::kMagic, 8);
        header_->version = JournalHeader::kVersion;
        header_->record_size = sizeof(JournalRecord);
        header_->n_symbols = static_cast<std::uint32_t>(n_symbols);
        header_->max_orders = max_orders;
        header_->symbols_tag = symbols_tag;
        header_->checksum = header_->expected_checksum();
        (void)msync(base_, kJournalDataOffset, MS_SYNC);  // without a header the rest is useless
    }
    // Goes on with an existing file behind its last good record.
    JournalWriter(const JournalReader& old, std::uint64_t capacity)
        : fd_(::open(old.path().c_str(), O_RDWR | O_CLOEXEC)),
          capacity_(capacity),
          count_(old.records().size()) {
        if (!fd_) net::throw_errno("journal: cannot open " + old.path());
        lock(old.path());
        // Really cut the damaged end off. Good records BEHIND a damaged one could
        // otherwise come back to life once we have written up to them.
        if (ftruncate(fd_.get(), static_cast<off_t>(used_bytes())) != 0)
            net::throw_errno("journal: cannot cut " + old.path());
        map(old.path());
        header_ = reinterpret_cast<JournalHeader*>(base_);
        header_->count = count_;
        header_->clean = 0;
        (void)msync(base_, kJournalDataOffset, MS_SYNC);
    }
    ~JournalWriter() {
        (void)msync(base_, used_bytes(), MS_SYNC);
        header_->clean = 1;  // only now: the records are safely on the disk
        (void)msync(base_, kJournalDataOffset, MS_SYNC);
        munmap(base_, bytes_);
        // Clean exit: give back the unused tail. A failure here is harmless.
        (void)!ftruncate(fd_.get(), static_cast<off_t>(used_bytes()));
    }
    JournalWriter(const JournalWriter&) = delete;
    JournalWriter& operator=(const JournalWriter&) = delete;

    // False when full. The caller must then refuse the command.
    LE_INLINE bool append(const Command& c) noexcept {
        if (LE_UNLIKELY(count_ == capacity_)) return false;
        JournalRecord r;
        r.command = c;
        r.seq = count_ + 1;
        r.check = r.expected_check();
        std::memcpy(base_ + used_bytes(), &r, sizeof r);
        // release: the record is in place before the count includes it.
        std::atomic_ref(header_->count).store(++count_, std::memory_order_release);
        return true;
    }
    std::uint64_t count() const noexcept { return count_; }
    std::uint64_t remaining() const noexcept { return capacity_ - count_; }

private:
    std::size_t used_bytes() const noexcept {
        return kJournalDataOffset + count_ * sizeof(JournalRecord);
    }
    // Two exchanges writing one journal would destroy it. The kernel drops the
    // lock when the process ends, no matter how.
    void lock(const std::string& path) {
        if (flock(fd_.get(), LOCK_EX | LOCK_NB) != 0)
            net::throw_errno("journal: in use by another process: " + path);
    }
    void map(const std::string& path) {
        bytes_ = kJournalDataOffset + capacity_ * sizeof(JournalRecord);
        // Reserve real disk blocks now. A sparse file on a full disk would kill
        // us with SIGBUS in the middle of trading.
        if (const int err = posix_fallocate(fd_.get(), 0, static_cast<off_t>(bytes_)); err != 0) {
            errno = err;
            net::throw_errno("journal: cannot reserve space for " + path);
        }
        // MAP_POPULATE: take the page faults now, not on the hot path.
        void* p = mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE,
                       fd_.get(), 0);
        if (p == MAP_FAILED) net::throw_errno("journal: mmap " + path);
        base_ = static_cast<std::uint8_t*>(p);
    }

    net::Fd fd_;
    std::uint64_t capacity_, count_ = 0;
    std::size_t bytes_ = 0;
    std::uint8_t* base_ = nullptr;
    JournalHeader* header_ = nullptr;
};

}  // namespace le
